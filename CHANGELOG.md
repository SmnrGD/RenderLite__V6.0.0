# RenderLite Changelog

# v1.6.3
* Removed Hide Windows taskbar
* Moved Restore previous settings to the bottom of the Other menu

# v1.6.2
* Added a Hide Windows taskbar toggle to the Other menu

# v1.6.1
* Added a one-time Restore previous settings action
* Clarified that Geode saves changed settings between launches and updates

# v1.6.0
* Added Hardware-Accelerated GPU Scheduling control with administrator permission and previous-value restore

# v1.5.9
* Removed the Fast loading feature and its setting

# v1.5.8
* Removed experimental anti-crash exception handling to avoid continuing after an access violation
* Made the restore command runner time-limited and non-blocking while collecting command output
* Replaced dynamic PowerShell expression execution with direct script invocation
* Preserved the previous GPU preference and restore it when Windows default is selected
* Improved timer-resolution error handling
* Replaced the detached title-bar thread with a joinable C++20 thread
* Check power-plan activation results before registering restoration

# v1.5.7
* Fixed fullscreen optimization restore script formatting
* Fixed registry restore commands and improved safe backup of Windows settings
* Kept GPU preference persistent so it can take effect after a game restart

# v1.5.6
* Added fullscreen optimization control
* Improved automatic restoration of Windows settings when the game closes
* Renamed Main thread priority to Thread priority control
* Moved Disable priority boost to the Performance section
* Removed Background apps priority settings
* Updated settings descriptions

# v1.5.5
* Restored Background apps disk priority option
* Restored Background apps memory priority option
* Added disk and memory priority handling back to Background apps
* Updated mod settings and description

# v1.5.0
* Added Main thread priority and Disable priority boost
* Added disk priority and memory priority for Background apps
* Added Turn off Game DVR

# v1.4.0
* Removed Draw divide, Render FPS and Game logic FPS
* Moved Fast loading to the Other section

# v1.3.2
* Fixed the dark title bar only showing after switching to another window

# v1.3.1
* Settings are now grouped: performance settings first, other settings below

# v1.3.0
* Settings that need a restart now show a Restart button
* Maximum Render FPS and Game logic FPS is now 480
* Dark window title bar now also works with borderless windows
* Anti-crash is now off by default
* Added this changelog

# v1.2.0
* Added Draw divide: draws the picture at a lower frame rate than the game logic
* Added a hotkey to switch Draw divide on and off
* Added Game logic FPS and Render FPS settings
* Added a dark window title bar

# v1.1.0
* Added power plan, background apps and focus mode
* Added GPU preference
* Added fast loading
* Added experimental anti-crash

# v1.0.0
* Initial release
* Process priority, power throttling and timer resolution
