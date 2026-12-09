#include "importer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "host.h"

namespace fs = std::filesystem;

namespace {

struct Disc {
    std::ifstream f;
    int sectorSize = 2048, dataOffset = 0;
    bool open(const std::string& path, std::string& err) {
        std::string p = path;
        std::string lower = p;
        for (auto& c : lower) c = (char)tolower((unsigned char)c);
        if (lower.size() > 4 && lower.substr(lower.size() - 4) == ".cue") {
            std::ifstream cf(p);
            std::string line, bin;
            while (std::getline(cf, line)) {
                size_t a = line.find("FILE");
                if (a == std::string::npos) continue;
                size_t q1 = line.find('"', a), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                if (q1 != std::string::npos && q2 != std::string::npos) bin = line.substr(q1 + 1, q2 - q1 - 1);
                else {
                    std::string rest = line.substr(a + 4);
                    size_t s = rest.find_first_not_of(' ');
                    size_t e = rest.find(' ', s);
                    bin = rest.substr(s, e - s);
                }
                break;
            }
            if (bin.empty()) { err = "The .cue file doesn't name a .bin file."; return false; }
            fs::path bp = fs::path(p).parent_path() / bin;
            if (!fs::exists(bp)) {
                // case-insensitive search in the same folder
                std::error_code ec;
                for (auto& e : fs::directory_iterator(fs::path(p).parent_path(), ec)) {
                    std::string n = e.path().filename().string(), b2 = bin;
                    for (auto& c : n) c = (char)tolower((unsigned char)c);
                    for (auto& c : b2) c = (char)tolower((unsigned char)c);
                    if (n == b2) { bp = e.path(); break; }
                }
            }
            p = bp.string();
        }
        f.open(p, std::ios::binary);
        if (!f) { err = "Could not open " + p; return false; }
        f.seekg(0, std::ios::end);
        uint64_t size = (uint64_t)f.tellg();
        f.seekg(0);
        unsigned char hdr[16] = {};
        f.read((char*)hdr, 16);
        static const unsigned char sync[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
        if (memcmp(hdr, sync, 12) == 0) {
            sectorSize = 2352;
            dataOffset = hdr[15] == 2 ? 24 : 16;
        } else if (size % 2352 == 0 && size % 2048 != 0) {
            sectorSize = 2352;
            dataOffset = 16;
        }
        return true;
    }
    bool read(uint32_t lba, uint8_t* out, uint32_t count = 1) {
        for (uint32_t i = 0; i < count; i++) {
            f.seekg((std::streamoff)(lba + i) * sectorSize + dataOffset);
            f.read((char*)out + 2048 * i, 2048);
            if (!f) return false;
        }
        return true;
    }
};

struct Entry {
    std::string name;
    uint32_t lba, size;
    bool dir;
};

std::vector<Entry> readDir(Disc& d, uint32_t lba, uint32_t size) {
    std::vector<Entry> out;
    std::vector<uint8_t> buf(((size + 2047) / 2048) * 2048);
    if (!d.read(lba, buf.data(), (uint32_t)buf.size() / 2048)) return out;
    size_t p = 0;
    while (p < size) {
        uint8_t len = buf[p];
        if (len == 0) { p = (p / 2048 + 1) * 2048; continue; }
        Entry e;
        memcpy(&e.lba, &buf[p + 2], 4);
        memcpy(&e.size, &buf[p + 10], 4);
        e.dir = buf[p + 25] & 2;
        uint8_t nl = buf[p + 32];
        e.name.assign((const char*)&buf[p + 33], nl);
        size_t semi = e.name.find(';');
        if (semi != std::string::npos) e.name = e.name.substr(0, semi);
        if (!e.name.empty() && e.name.back() == '.') e.name.pop_back();
        for (auto& c : e.name) c = (char)toupper((unsigned char)c);
        if (!(nl == 1 && (buf[p + 33] == 0 || buf[p + 33] == 1))) out.push_back(e);
        p += len;
    }
    return out;
}

// Copies a directory tree from the disc. Names are kept in the disc's upper case.
bool copyTree(Disc& d, const Entry& dir, const fs::path& dst, uint64_t& done, uint64_t total,
              const std::function<void(float)>& progress, std::string& error) {
    std::error_code ec;
    fs::create_directories(dst, ec);
    std::vector<uint8_t> buf(2048 * 64);
    for (auto& e : readDir(d, dir.lba, dir.size)) {
        if (e.dir) {
            if (!copyTree(d, e, dst / e.name, done, total, progress, error)) return false;
            continue;
        }
        fs::path out = dst / e.name;
        if (fs::file_size(out, ec) == e.size && !ec) { done += e.size; continue; }  // resumed import
        fs::path tmp = out;
        tmp += ".part";
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) { error = "Could not write " + tmp.string(); return false; }
        uint32_t remain = e.size, lba = e.lba;
        while (remain) {
            uint32_t secs = std::min<uint32_t>(64, (remain + 2047) / 2048);
            if (!d.read(lba, buf.data(), secs)) { error = "Read error in the CD image (it may be incomplete)."; return false; }
            uint32_t n = std::min<uint32_t>(remain, secs * 2048);
            o.write((const char*)buf.data(), n);
            remain -= n;
            lba += secs;
            done += n;
            if (progress && total) progress((float)done / (float)total);
        }
        o.close();
        fs::rename(tmp, out, ec);
        if (ec) { error = "Could not write " + out.string(); return false; }
    }
    return true;
}

uint64_t treeSize(Disc& d, const Entry& dir, int depth = 0) {
    uint64_t n = 0;
    if (depth > 8) return 0;
    for (auto& e : readDir(d, dir.lba, dir.size)) n += e.dir ? treeSize(d, e, depth + 1) : e.size;
    return n;
}

}  // namespace

// The game folder on the CD is CIVILWAR\ENGLISH (156 MB): the program, its DLLs, scenarios, and the
// COMMON\CD* art, sound, music and video folders. It is copied to <data>/CD and played as drive D:.
static const uint64_t kExeSize = 613888;

static fs::path cdGameDir(const std::string& dataDir) { return fs::path(dataDir) / "CD" / "CIVILWAR" / "ENGLISH"; }

bool cdImported(const std::string& dataDir) {
    std::error_code ec;
    fs::path dir = cdGameDir(dataDir);
    return fs::file_size(dir / "BOBBYLEE.EXE", ec) == kExeSize && fs::exists(dir / "LANGUAGE.DLL", ec) &&
           fs::exists(dir / "COMMON" / "CDPICS", ec) && fs::exists(fs::path(dataDir) / "CD" / ".imported", ec);
}

bool importCD(const std::string& imagePath, const std::string& dataDir, std::function<void(float)> progress,
              std::string& error) {
    Disc d;
    if (!d.open(imagePath, error)) return false;
    uint8_t pvd[2048];
    if (!d.read(16, pvd) || memcmp(pvd + 1, "CD001", 5) != 0) {
        error = "This doesn't look like a CD image (no ISO 9660 file system found).";
        return false;
    }
    Entry root{"", 0, 0, true};
    memcpy(&root.lba, pvd + 156 + 2, 4);
    memcpy(&root.size, pvd + 156 + 10, 4);
    const Entry* cw = nullptr;
    auto top = readDir(d, root.lba, root.size);
    for (auto& e : top) if (e.dir && e.name == "CIVILWAR") cw = &e;
    std::vector<Entry> langs;
    const Entry* en = nullptr;
    if (cw) {
        langs = readDir(d, cw->lba, cw->size);
        for (auto& e : langs) if (e.dir && e.name == "ENGLISH") en = &e;
    }
    if (!en) {
        error = "This CD image doesn't contain Robert E. Lee: Civil War General (no CivilWar\\English folder was found).";
        return false;
    }
    auto files = readDir(d, en->lba, en->size);
    const Entry* exe = nullptr;
    for (auto& e : files) if (e.name == "BOBBYLEE.EXE") exe = &e;
    if (!exe || exe->size != kExeSize) {
        error = "This CD image has a different version of Civil War General than the one this port supports "
                "(BOBBYLEE.EXE should be 613,888 bytes).";
        return false;
    }
    uint64_t total = treeSize(d, *en), done = 0;
    if (!copyTree(d, *en, cdGameDir(dataDir), done, total, progress, error)) return false;
    std::ofstream(fs::path(dataDir) / "CD" / ".imported") << "ok\n";
    if (!cdImported(dataDir)) {
        error = "The game files on this CD image are incomplete.";
        return false;
    }
    return true;
}

// Lays out the hard-disk install the way the game's setup does (a "minimum" install that plays art,
// sound and video from the CD): C:\SIERRA\CIVILWAR with the program, its DLLs, data and help files,
// COMMON\SAVEGAME and CIVILWAR.INI.
void prepareDrives(const std::string& dataDir) {
    std::error_code ec;
    fs::path src = cdGameDir(dataDir);
    fs::path dst = fs::path(dataDir) / "C" / "SIERRA" / "CIVILWAR";
    fs::create_directories(dst / "COMMON" / "SAVEGAME", ec);
    fs::create_directories(dst / "LOGS", ec);
    fs::create_directories(fs::path(dataDir) / "C" / "WINDOWS" / "TEMP", ec);
    for (auto& e : fs::directory_iterator(src, ec)) {
        if (!e.is_regular_file()) continue;
        fs::path out = dst / e.path().filename();
        if (fs::exists(out, ec) && fs::file_size(out, ec) == e.file_size()) continue;
        fs::copy_file(e.path(), out, fs::copy_options::overwrite_existing, ec);
    }
    for (auto& e : fs::directory_iterator(src / "COMMON" / "SAVEGAME", ec)) {
        fs::path out = dst / "COMMON" / "SAVEGAME" / e.path().filename();
        if (!fs::exists(out, ec)) fs::copy_file(e.path(), out, ec);
    }
    // The game reads CDRootPath (to which it adds CIVILWAR\<Language>\) and GamePath; each line's
    // end becomes a backslash.
    fs::path ini = dst / "CIVILWAR.INI";
    if (!fs::exists(ini, ec)) {
        std::ofstream o(ini, std::ios::binary);
        o << "CDRootPath=D:\r\nGamePath=C:\\SIERRA\\CivilWar\r\nVictoryWeightP1=10\r\nVictoryWeightP2=12\r\nLanguage=English\r\n";
    }
}
