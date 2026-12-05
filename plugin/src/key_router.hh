#pragma once
#include <Windows.h>

#include <array>
#include <cstdint>

namespace nppdoom
{
    class doom_player;

    // Sends each key stroke (a press and its release) to Notepad++, DOOM, or nowhere.
    // DOOM always gets the release of a key it got the press of, wherever the focus is by then.
    class key_router final
    {
    public:
        // Returns `true` to block the key. `player` is null while DOOM isn't running.
        bool process_key_event(DWORD vk, bool released, bool repeated, doom_player* player);

        // Releases DOOM's held keys in the engine and ignores the rest of their strokes.
        void drop_doom_strokes(doom_player& player);

    private:
        enum class route : uint8_t {
            notepad,    // also when the key is up
            doom,
            dropped,    // released in DOOM while the key is still held down
        };

        bool _doom_holds(int key) const;

    private:
        std::array<route, 256> _routes{};
        std::array<int, 256> _keys{};   // engine key of each `route::doom` stroke
    };

} // namespace
