// DataSearch — see DataSearch.h. Directory walking uses Win32 FindFirstFile on
// Windows and POSIX opendir/stat elsewhere; file scanning reads in overlapping
// chunks so a match spanning a chunk boundary is still found, and large ISOs never
// have to be held in memory at once.

#include "DataSearch.h"
#include "saturnexplorer/SeFilePath.h"   // UTF-8 paths on Windows (A12-25)

#include <algorithm>
#include <fstream>

#include "Prs.h"

#ifdef _WIN32
#ifndef NOMINMAX
// Same guard IsoBuilder.cpp carries, and for the same reason: MSVC's <windef.h> defines min() and
// max() as macros unless this is set, and the expansion turns the std::min below into std::( --
// "error C2589: '(': illegal token on right side of '::'". Defending the file is better than
// relying on every target that compiles it to pass -DNOMINMAX, which is how this was missed: the
// frontend and TopBarTests set it, so a new test target compiling this file was the first thing to
// find out that it has to.
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace sfe
{

bool IsDirectory(const std::string& path)
{
#ifdef _WIN32
    const DWORD a = ::GetFileAttributesA(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool PathExists(const std::string& path)
{
#ifdef _WIN32
    return ::GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
#endif
}

namespace
{

// How deep the walk will go. A data directory nested past this is not something the
// search is for, and the cap is a second line of defence behind the symlink rule below:
// a cycle the link check somehow misses still terminates instead of exhausting the stack.
const int kMaxSearchDepth = 32;

// `dir` plus one separator. A root picked as a drive (V:\ ) or typed with a trailing slash already ends in one, and
// adding another showed every result with a doubled separator after the root.
std::string WithSeparator(const std::string& dir, char sep)
{
    if (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) return dir;
    return dir + sep;
}

void EnumerateFiles(const std::string& dir, std::vector<std::string>& out, int depth)
{
    if (depth > kMaxSearchDepth)
    {
        return;
    }
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    const std::string base = WithSeparator(dir, '\\');
    const std::string pattern = base + "*";
    HANDLE h = ::FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
    {
        return;
    }
    do
    {
        const std::string name = fd.cFileName;
        if (name == "." || name == "..")
        {
            continue;
        }
        const std::string full = base + name;
        // Do not descend through a junction or directory symlink: one pointing at an
        // ancestor is a cycle, and the walk would recurse until the stack ran out.
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        {
            EnumerateFiles(full, out, depth + 1);
        }
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            continue;   // reparse point: skip rather than follow
        }
        else
        {
            out.push_back(full);
        }
    } while (::FindNextFileA(h, &fd));
    ::FindClose(h);
#else
    const std::string base = WithSeparator(dir, '/');
    DIR* d = ::opendir(dir.c_str());
    if (!d)
    {
        return;
    }
    while (struct dirent* e = ::readdir(d))
    {
        const std::string name = e->d_name;
        if (name == "." || name == "..")
        {
            continue;
        }
        const std::string full = base + name;
        // lstat, not stat: stat resolves the link, so a directory symlink pointing at an
        // ancestor reports as a directory and the walk recurses into itself forever. On
        // macOS that is easy to hit by accident -- a data folder holding a convenience
        // link back to its parent is enough.
        struct stat st;
        if (::lstat(full.c_str(), &st) != 0)
        {
            continue;
        }
        if (S_ISLNK(st.st_mode))
        {
            // A link to a regular file is still worth searching; a link to a directory is
            // the cycle risk, so resolve it only far enough to tell the two apart.
            struct stat target;
            if (::stat(full.c_str(), &target) == 0 && S_ISREG(target.st_mode))
            {
                out.push_back(full);
            }
            continue;
        }
        if (S_ISDIR(st.st_mode))
        {
            EnumerateFiles(full, out, depth + 1);
        }
        else if (S_ISREG(st.st_mode))
        {
            out.push_back(full);
        }
    }
    ::closedir(d);
#endif
}

// Scan one file for the needle, appending match offsets. Overlapping chunk reads
// (carry the trailing len-1 bytes) so a match straddling a chunk boundary is found.
void SearchFile(const std::string& path, const uint8_t* needle, size_t len,
                std::vector<uint64_t>& offsets, size_t maxHits)
{
    if (len == 0)
    {
        return;
    }
    std::ifstream f(se::NativePath(path).c_str(), std::ios::binary);
    if (!f)
    {
        return;
    }

    const size_t kChunk = 8u << 20;   // 8 MiB
    std::vector<uint8_t> buf(kChunk);
    std::vector<uint8_t> comb;        // tail-carry + this chunk
    std::vector<uint8_t> tail;        // trailing (len-1) bytes of the previous chunk
    uint64_t filePos = 0;             // file offset of the first byte of `buf`

    while (f)
    {
        f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(kChunk));
        const std::streamsize got = f.gcount();
        if (got <= 0)
        {
            break;
        }
        comb.clear();
        comb.reserve(tail.size() + static_cast<size_t>(got));
        comb.insert(comb.end(), tail.begin(), tail.end());
        comb.insert(comb.end(), buf.begin(), buf.begin() + got);

        // comb index i maps to file offset (filePos - tail.size()) + i.
        const uint64_t combBase = filePos - tail.size();
        size_t from = 0;
        while (from + len <= comb.size())
        {
            auto it = std::search(comb.begin() + from, comb.end(), needle, needle + len);
            if (it == comb.end())
            {
                break;
            }
            const size_t pos = static_cast<size_t>(it - comb.begin());
            offsets.push_back(combBase + pos);
            if (maxHits != 0 && offsets.size() >= maxHits)
            {
                return;
            }
            from = pos + 1;
        }

        const size_t keep = std::min(len - 1, comb.size());
        tail.assign(comb.end() - keep, comb.end());
        filePos += static_cast<uint64_t>(got);
    }
}

enum class ReadStatus { Ok, OpenFailed, TooLarge };

// Read an entire file into `data`. Used by the PRS scan, which needs random access to try
// decompression at every offset. If `maxBytes` is nonzero and the file exceeds it, returns
// TooLarge *without* allocating/reading (so an oversized disc image is skipped cheaply, not
// slurped into memory just to be rejected). The size is read from the same open used to
// read the data — no separate stat.
ReadStatus ReadWholeFile(const std::string& path, std::vector<uint8_t>& data, uint64_t maxBytes)
{
    std::ifstream f(se::NativePath(path).c_str(), std::ios::binary | std::ios::ate);
    if (!f)
    {
        return ReadStatus::OpenFailed;
    }
    const std::streamoff size = f.tellg();
    if (size <= 0)
    {
        data.clear();
        return ReadStatus::Ok;
    }
    if (maxBytes && static_cast<uint64_t>(size) > maxBytes)
    {
        return ReadStatus::TooLarge;
    }
    data.resize(static_cast<size_t>(size));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(data.data()), size);
    data.resize(static_cast<size_t>(f.gcount()));
    return ReadStatus::Ok;
}

// Scan one file for the needle appearing inside a PRS-compressed block: try to decompress
// starting at every offset and check whether the needle lands in the decompressed output.
// Records the offset of each compressed block that yields a match. Mirrors the approach of
// SakuraTaisen's FindCompressedData, but bounds-checked and cancellable.
void SearchFilePrs(const std::string& path, const uint8_t* needle, size_t len,
                   std::vector<uint64_t>& offsets, size_t maxHits, SearchProgress* progress)
{
    if (len == 0)
    {
        return;
    }
    std::vector<uint8_t> data;
    const ReadStatus rs = ReadWholeFile(path, data, kPrsMaxFileBytes);
    if (rs == ReadStatus::TooLarge)
    {
        if (progress)
        {
            progress->filesSkipped.fetch_add(1, std::memory_order_relaxed);
        }
        return;   // a byte-by-byte decompress scan of a huge image is impractical
    }
    if (rs != ReadStatus::Ok || data.size() < 3)
    {
        return;
    }
    if (progress)
    {
        progress->curFileSize.store(data.size(), std::memory_order_relaxed);
    }

    PRSDecompressor dec;   // reused across offsets; each Uncompress frees the previous buffer
    const size_t last = data.size() >= 3 ? data.size() - 3 : 0;
    uint64_t emitted = 0;   // total decompressed bytes produced for this file, against the budget
    for (size_t start = 0; start <= last; ++start)
    {
        // Poll for cancellation and publish progress only occasionally (atomics aren't free).
        if ((start & 0x3FFF) == 0)
        {
            if (progress)
            {
                if (progress->cancel.load(std::memory_order_relaxed))
                {
                    return;
                }
                progress->curOffset.store(start, std::memory_order_relaxed);
            }
        }

        // A sound rejection for one load, and it lands where the cost is.
        //
        // A PRS stream's first control bit (the low bit of the first byte -- FetchBit reads LSB
        // first) chooses literal or copy. A copy at output position 0 has nothing behind it to
        // copy from, so the decoder rejects it; the only other way a stream can begin with a
        // clear bit is the end-of-stream marker, which emits nothing and so cannot contain a
        // needle. An offset whose first byte is even therefore cannot produce a match.
        //
        // Measured, this is worth nothing on incompressible data -- a garbage stream faults after
        // a few operations whether or not this test runs -- and about 6x on a mostly-zero 2 MiB
        // file, where offsets decode successfully and run for a long time before failing. That is
        // the shape of the problem: the offsets this discards are the expensive ones.
        if ((data[start] & 1u) == 0)
        {
            continue;
        }

        const uint64_t budget = progress ? progress->prsOutputBudget.load(std::memory_order_relaxed)
                                        : kPrsMaxFileOutputBytes;
        if (emitted >= budget)
        {
            // Out of budget with offsets left to try. Stop and say so, rather than returning the
            // hits found so far as though the file had been searched to the end.
            if (progress)
            {
                progress->filesBudgetExhausted.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }

        if (!dec.UncompressData(data.data() + start,
                                static_cast<unsigned int>(data.size() - start),
                                kPrsMaxBlockBytes))
        {
            emitted += dec.mLastOutputBytes;   // a failed decode still emitted what it emitted
            continue;
        }
        emitted += dec.mLastOutputBytes;
        if (dec.mUncompressedDataSize < len)
        {
            continue;
        }
        const uint8_t* out = reinterpret_cast<const uint8_t*>(dec.mpUncompressedData);
        if (std::search(out, out + dec.mUncompressedDataSize, needle, needle + len) !=
            out + dec.mUncompressedDataSize)
        {
            offsets.push_back(static_cast<uint64_t>(start));
            if (maxHits != 0 && offsets.size() >= maxHits)
            {
                return;
            }
        }
    }
}

}  // namespace

size_t SearchData(const std::vector<std::string>& roots, const uint8_t* needle, size_t len,
                  SearchCompression comp, std::vector<DataSearchHit>& hits,
                  size_t maxHitsPerFile, SearchProgress* progress)
{
    // Expand every root (file or directory) into a flat, de-duplicated file list.
    std::vector<std::string> files;
    for (const std::string& root : roots)
    {
        if (IsDirectory(root))
        {
            EnumerateFiles(root, files, 0);
        }
        else if (PathExists(root))
        {
            files.push_back(root);
        }
    }
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());

    if (progress)
    {
        progress->filesTotal.store(files.size(), std::memory_order_relaxed);
    }

    for (const std::string& file : files)
    {
        if (progress && progress->cancel.load(std::memory_order_relaxed))
        {
            break;
        }

        std::vector<uint64_t> offsets;
        if (comp == SearchCompression::Prs)
        {
            // SearchFilePrs skips (and accounts for) files over kPrsMaxFileBytes itself.
            SearchFilePrs(file, needle, len, offsets, maxHitsPerFile, progress);
        }
        else
        {
            SearchFile(file, needle, len, offsets, maxHitsPerFile);
        }

        if (!offsets.empty())
        {
            DataSearchHit hit;
            hit.path = file;
            hit.offsets = std::move(offsets);
            hits.push_back(std::move(hit));
        }
        if (progress)
        {
            progress->filesScanned.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return files.size();
}

}  // namespace sfe
