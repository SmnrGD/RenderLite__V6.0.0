# RenderLite

<cy>A performance toolkit for Geometry Dash.</c>

Get more out of your PC while you play. Every feature can be turned on or off, and most have an adjustable strength. The strongest option is always named in the setting's description.

Source and updates: [github.com/SmnrGD/RenderLite__V6.0.0](https://github.com/SmnrGD/RenderLite__V6.0.0)

## <cg>Performance</c>

- **Process priority:** gives the game more CPU time. <cg>Strongest: High.</c>
- **Thread priority control:** adjusts the game's main thread priority. Highest is not always faster, so test what works best.
- **Disable priority boost:** stops Windows from changing the game's thread priorities on its own, for steadier timing.
- **Power throttling:** stops Windows from slowing the game down to save power. <cg>Strongest: CPU and timer throttling off.</c>
- **Timer resolution:** more precise frame timing. <cg>Strongest: 1 ms.</c>
- **Power plan:** switch between Balanced, High performance and Ultimate performance while you play. <cg>Strongest: Ultimate performance.</c> Your old plan comes back when the game closes.
- **GPU preference:** picks which graphics card the game uses. <cg>Strongest: High performance GPU.</c> The selected preference stays saved in Windows so it can take effect after a game restart. The previous GPU preference is restored when you choose Windows default. <cy>Requires a game restart.</c>
- **Fullscreen optimization control:** lets you use Windows' default fullscreen optimizations or disable them for Geometry Dash. The original setting is restored when the game closes.
- **Turn off Game DVR:** turns off Windows background game recording while you play. Off by default.

## <cg>Other</c>

- **Focus mode:** hides Windows notification pop-ups while you play. Off by default.
- **Fast loading:** uses a very short frame interval to reduce waiting between scheduled startup steps. This can also reduce pauses between Geode's queued loading steps, but it cannot make an individual mod initialization or asset-loading operation faster. The actual improvement depends on what is limiting startup. <cy>Requires a game restart.</c>
- **Dark window title bar:** makes the window's title bar dark instead of white in windowed mode. Off by default.

## <cy>Good to know</c>

- These options do not guarantee higher FPS. They may improve frame pacing on some systems, but results vary.
- **Automatic performance restore:** RenderLite restores temporary Windows changes when Geometry Dash closes, including after a crash. This includes fullscreen optimization, Game DVR values, notification settings and the power plan. Process and thread settings are automatically cleared by Windows when the game process exits. GPU preference is intentionally kept because Windows needs it before the next game launch; choose **Windows default** to remove the override.
- The dark title bar only shows in windowed mode. In fullscreen and borderless mode there is no title bar to color.
- Fast loading works best with V-Sync off. It can reduce idle time between scheduled loading steps, including Geode's main-thread loading steps, but it does not accelerate the work performed inside an individual step.
- Focus mode only hides pop-ups. Windows does not let mods switch its Focus assist on.
