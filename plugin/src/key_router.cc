#include "key_router.hh"
#include "doom_session.hh"
#include "mjdoom/mjdoom.h"
#include "sci_control.hh"
#include "utils.hh"

#include <cctype>
#include <cstddef>
#include <optional>
#include <utility>

namespace nppdoom
{
    namespace
    {
        // Engine key a Windows virtual key sends to DOOM, none for keys DOOM doesn't use.
        std::optional<int> map_doom_key(const DWORD vk)
        {
            /**
             * F           : Fire
             * E           : Use
             * W/A/S/D     : Forward / Strafe Left / Backward / Strafe Right
             * Up/Down     : Forward / Backward
             * Left/Right  : Turn Left / Turn Right
             * Shift       : Run
             * Escape      : Open / Close Menu
             * Enter       : Select Menu Item
             * Space       : Use
             * Tab         : Automap
             * Backspace   : Menu Back / Erase
             * -/=         : Smaller / Larger View, Automap Zoom
             * F1          : Help Screen
             * Other letters and digits pass through unchanged.
             */
            switch (vk) {
            // Sent as the keys of MJDOOM's default bindings. (fire = right Ctrl, use = space, strafe = `,` / `.`)
            case 'F':           return MJ_KEY_RCTRL;
            case 'E':           return ' ';
            case 'W':           return MJ_KEY_UPARROW;
            case 'A':           return ',';
            case 'S':           return MJ_KEY_DOWNARROW;
            case 'D':           return '.';

            case VK_UP:         return MJ_KEY_UPARROW;
            case VK_LEFT:       return MJ_KEY_LEFTARROW;
            case VK_DOWN:       return MJ_KEY_DOWNARROW;
            case VK_RIGHT:      return MJ_KEY_RIGHTARROW;
            case VK_RETURN:     return MJ_KEY_ENTER;
            case VK_ESCAPE:     return MJ_KEY_ESCAPE;
            case VK_SHIFT:      return MJ_KEY_RSHIFT;
            case VK_F1:         return MJ_KEY_F1;
            case VK_SPACE:      return ' ';
            case VK_TAB:        return MJ_KEY_TAB;
            case VK_BACK:       return MJ_KEY_BACKSPACE;
            case VK_OEM_MINUS:  return '-';
            case VK_OEM_PLUS:   return '=';
            default:            break;
            }

            const bool letter_or_digit = ('A' <= vk && vk <= 'Z') || ('0' <= vk && vk <= '9');
            if (letter_or_digit) { return std::tolower(static_cast<int>(vk)); }
            return std::nullopt;
        }

    } // namespace

    bool key_router::process_key_event(const DWORD vk, const bool released, const bool repeated, doom_session* const doom)
    {
        const size_t i = vk & 0xFF;

        if (_routes[i] == route::dropped) {
            if (released) { _routes[i] = route::notepad; return true; }
            if (repeated) { return true; }
            _routes[i] = route::notepad;    // a fresh press starts a new stroke
        }

        const bool doom_focused = doom && doom->takes_keys();

        if (released) {
            if (_routes[i] != route::doom) { return false; }
            // The release goes to DOOM wherever the focus is.
            _routes[i] = route::notepad;
            const int key = std::exchange(_keys[i], 0);
            // An engine key that several virtual keys send goes up only when none of them holds it.
            if (doom && !this->_doom_holds(key)) { doom->post_key(key, 0, false); }
            return doom_focused;
        }

        // Ctrl and Alt combinations stay with Notepad++, as the key mapping passes neither modifier to DOOM.
        const bool with_modifier = ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0;
        if (!doom_focused || with_modifier) { return false; }

        if (const std::optional<int> key = map_doom_key(vk)) {
            _routes[i] = route::doom;
            _keys[i] = *key;
            const std::optional<wchar_t> ch = utils::vk_to_unshifted_char(vk);
            doom->post_key(*key, (ch && *ch >= L' ' && *ch < 0x7F) ? *ch : 0, true);    // DOOM knows printable ASCII only
            return true;
        }
        // `.` / `,`: next / previous render mode, F12: surface debug view. (on the first keydown, not on autorepeat)
        switch (vk) {
        case VK_OEM_PERIOD: if (!repeated) { doom->step_render_mode(1); } return true;
        case VK_OEM_COMMA:  if (!repeated) { doom->step_render_mode(-1); } return true;
        case VK_F12:        if (!repeated) { doom->toggle_surface_debug(); } return true;
        default:            return npp_utils::sci::is_editing_key(vk);    // keys that would edit the frame document or move its caret go nowhere
        }
    }

    void key_router::drop_doom_strokes(doom_session& doom)
    {
        for (size_t i = 0; i < _routes.size(); ++i) {
            if (_routes[i] != route::doom) { continue; }
            doom.post_key(std::exchange(_keys[i], 0), 0, false);
            _routes[i] = route::dropped;
        }
    }

    bool key_router::_doom_holds(const int key) const
    {
        for (size_t i = 0; i < _routes.size(); ++i) {
            if (_routes[i] == route::doom && _keys[i] == key) { return true; }
        }
        return false;
    }

} // namespace
