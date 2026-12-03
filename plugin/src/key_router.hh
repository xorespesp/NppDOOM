#pragma once
#include <Windows.h>

#include <array>
#include <cstdint>

namespace nppdoom
{
    class doom_session;

    // Where each key's current stroke goes. (a stroke runs from a press to its release)
    // A stroke ends where its press went. (Notepad++ must not get the release of a press it never saw)
    class key_router final
    {
    public:
        // `true` stops the key here. `doom` is null while DOOM isn't running.
        bool process_key_event(DWORD vk, bool released, bool repeated, doom_session* doom);

        // Lets go of DOOM's keys in the engine and drops what is left of their strokes.
        void drop_doom_strokes(doom_session& doom);

    private:
        enum class route : uint8_t {
            notepad,    // also when the key is up
            doom,
            dropped,    // DOOM let go of the key while it is still down
        };

        bool _doom_holds(int key) const;

    private:
        std::array<route, 256> _routes{};
        std::array<int, 256> _keys{};   // engine key of each `route::doom` stroke
    };

} // namespace
