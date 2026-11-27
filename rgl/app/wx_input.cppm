module;
// wx 键码 → SDL 键码 + 事件投递（wx 外壳专用；GTK/wx/SDL 头只在本 GMF）。
// 为什么单独一个模块：main:wx 的类/file 预算已经贴线，而这段映射是纯函数——搬出去后
// 面板/视口/引擎线程的代码仍在 main:wx，键位翻译可独立复核。
#include <wx/wx.h>
#include <SDL3/SDL.h>

export module wx_input;

import rlstd;

namespace RGL {

/**
 * wx 键码 + Unicode → SDL 键码（只覆盖动作层实际能用的键；不支持 = 0）。
 * @param keyCode wxKeyEvent::GetKeyCode()
 * @param unicode wxKeyEvent::GetUnicodeKey()（0 = 无字符）
 * @return SDL 键码；0 = 不投递
 */
export uint32_t sdlKeyFromWx(int keyCode, uint32_t unicode) {
	if (keyCode >= 'A' && keyCode <= 'Z')
		return static_cast<uint32_t>(keyCode - 'A' + 'a');
	if (keyCode >= '0' && keyCode <= '9')
		return static_cast<uint32_t>(keyCode);
	if (keyCode >= WXK_F1 && keyCode <= WXK_F12)
		return SDLK_F1 + static_cast<uint32_t>(keyCode - WXK_F1);
	switch (keyCode) {
		case WXK_SPACE: return SDLK_SPACE;
		case WXK_RETURN:
		case WXK_NUMPAD_ENTER: return SDLK_RETURN;
		case WXK_ESCAPE: return SDLK_ESCAPE;
		case WXK_UP: return SDLK_UP;
		case WXK_DOWN: return SDLK_DOWN;
		case WXK_LEFT: return SDLK_LEFT;
		case WXK_RIGHT: return SDLK_RIGHT;
		default: break;
	}
	if (unicode >= 32 && unicode < 127)
		return unicode;
	return 0;
}

/** 投递一条 SDL 键盘事件（wx 线程 → 引擎唯一的 SDL_PollEvent 点）。 */
export void pushKey(int keyCode, uint32_t unicode, bool down, bool repeat) {
	const uint32_t key = sdlKeyFromWx(keyCode, unicode);
	if (key == 0)
		return;
	SDL_Event sdl{};
	sdl.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
	sdl.key.key = key;
	sdl.key.down = down;
	sdl.key.repeat = repeat;
	SDL_PushEvent(&sdl);
}

}  // namespace RGL