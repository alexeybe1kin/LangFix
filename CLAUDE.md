# LangFix: notes for AI agents

Read README.md first, above all "How it works".

- C with the Windows API only. No C runtime in the exe and no new dependencies.
- The keyboard hook must never wait: slow work goes to a thread.
- When in doubt, don't switch. A wrong fix is worse than a missed one.
- Normal typing never leaves the PC. Only text the user selects is sent, and only when they press an AI hotkey.
- No keys, real messages or personal text in the code, the corpus or the tests.
- Keep files under 600 lines.

Done means `build.bat` runs without warnings, CI passes and, on a PC with the Hebrew spellchecker, `e2e.exe` passes every case.
