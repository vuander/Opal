#pragma once
#include "providers.h"

#include <cstdint>
#include <string>
#include <vector>

// Song lyrics from LRCLIB (lrclib.net): free, open, no account, and usually time-synced.
// Works for any source (Spotify, YouTube Music, SoundCloud, local files): matched by artist, title and length.
namespace Lyrics
{
    struct Line
    {
        int64_t ms = -1;  // start time; -1 for unsynced lyrics
        std::string text;
    };
    struct Result
    {
        bool found = false;
        bool synced = false;
        bool instrumental = false;
        int durationMs = 0;  // length of the version the lyrics were timed on (0 = unknown)
        std::vector<Line> lines;
    };

    // Blocking (network): call from a worker thread. Results are cached per track.
    Result Fetch(const Track& t);
}
