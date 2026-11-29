# RenderLite

<cy>A performance toolkit for Geometry Dash.</c>

Get more out of your PC while you play. Every feature can be turned on or off, and most have an adjustable strength. The strongest option is always named in the setting's description.

Source and updates: [github.com/mikhailrasanen1304-dot/RenderLite](https://github.com/SmnrGD/RenderLite__V6.0.0)

## <cg>Performance</c>

- **Process priority:** gives the game more CPU time. <cg>Strongest: High.</c>
- **Main thread priority:** gives the game's main thread a higher priority than its other threads. <cg>Strongest: Highest.</c>
- **Disable priority boost:** stops Windows from changing the game's thread priorities on its own, for steadier timing.
- **Power throttling:** stops Windows from slowing the game down to save power. <cg>Strongest: CPU and timer throttling off.</c>
- **Timer resolution:** more precise frame timing. <cg>Strongest: 1 ms.</c>
- **Power plan:** switch between Balanced, High performance and Ultimate performance while you play. <cg>Strongest: Ultimate performance.</c> Your old plan comes back when the game closes.
- **Background apps:** lowers the priority of your other programs so the game gets most of the CPU. <cg>Strongest: Strongest.</c> They are restored when the game closes.
- **Background apps: disk priority and memory priority:** also lowers the disk and memory priority of those programs. They only work when Background apps is on.
- **GPU preference:** picks which graphics card the game uses. <cg>Strongest: High performance GPU.</c> <cy>Needs a restart (Geode shows a Restart button).</c>
- **Turn off Game DVR:** turns off Windows background game recording while you play. Off by default.

## <cg>Other</c>

- **Focus mode:** hides Windows notification pop-ups while you play. Off by default.
- **Fast loading:** speeds up the Geometry Dash loading screen. <cy>Needs a restart (Geode shows a Restart button).</c>
- **Anti-crash (experimental):** tries to skip a broken frame instead of closing the game. Off by default.
- **Dark window title bar:** makes the window's title bar dark instead of white in windowed mode. Off by default.

## <cy>Good to know</c>

- These options do not raise your FPS directly. They help most when other programs are using your CPU or when Windows is limiting the game.
- The dark title bar only shows in windowed mode. In fullscreen and borderless mode there is no title bar to color.
- Anti-crash cannot stop every crash, and the game may act oddly after an error.
- Fast loading works best with V-Sync off. It cannot speed up Geode's own loading.
- Focus mode only hides pop-ups. Windows does not let mods switch its Focus assist on.
- Power plan, Focus mode, Game DVR and Background apps are put back by a small hidden PowerShell helper after the game closes, even after a crash. Some antivirus programs may ask about it. If you do not want that, keep those settings off.
- If the game crashes, the disk and memory priority of background apps stay lowered until you restart those programs.
- Background apps never touches system programs, Discord, OBS or Steam.
