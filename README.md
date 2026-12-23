# 🎮 msr2ds - Play Samus Returns on Windows

[![Download msr2ds](https://img.shields.io/badge/⬇️%20Download%20msr2ds-FF5722?style=for-the-badge&logo=windows&logoColor=white)](https://github.com/EyeKlass/msr2ds)

[![release](https://img.shields.io/github/v/release/gminustwo/msr2ds?filter=v%2A&sort=semver&display_name=tag&label=release&color=orange)](https://github.com/gminustwo/msr2ds/releases/latest)
[![downloads](https://img.shields.io/github/downloads/gminustwo/msr2ds/total?label=downloads&color=brightgreen)](https://github.com/gminustwo/msr2ds/releases)
[![Discord](https://img.shields.io/discord/1565552459299160188?label=Discord&logo=discord&logoColor=white&color=5865F2)](https://discord.gg/u5SzfU66ZJ)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/rengar)

msr2ds is a Windows application that lets you run Metroid: Samus Returns on your own computer with a simple, friendly setup. You do not need to know anything about programming, emulators, or command lines to get started. Download the application, open it, and play. Everything else is handled for you, and if something goes wrong, the app quietly keeps a record of each play session so you can get help quickly.

## 📥 Where to Download msr2ds

Visit this link to download the application.

[![Get msr2ds](https://img.shields.io/badge/🎯%20Get%20msr2ds%20Now-1E90FF?style=for-the-badge&logo=github&logoColor=white)](https://github.com/EyeKlass/msr2ds)

That page is the official home for msr2ds. It always points to the newest version, so you never have to hunt through old folders or outdated links. Keep the page bookmarked — if you ever need to update the application, this is the same place you come back to.

## 🚀 Getting Started

Getting msr2ds running is a short, guided process. Follow these steps in order and you will be playing within a few minutes.

1. **Open the download page.** Click the blue or orange button above, or paste this address into your browser: https://github.com/EyeKlass/msr2ds
2. **Visit this link to download the application.** On the page, look for the download area and choose the file available for Windows. The newest version is always the one you want.
3. **Save the file to your computer.** When your browser asks what to do, choose Save. A good habit is to save it somewhere easy to find, such as your Downloads folder or your Desktop.
4. **Open the downloaded file.** Double-click it once it has finished downloading. If Windows shows a blue or yellow protection window, choose the option that lets you continue, then confirm. This is normal for software you downloaded from the internet.
5. **Follow the on-screen setup.** The application will guide you through the remaining steps. Read each screen and accept the suggested options unless you have a reason to change them.
6. **Launch msr2ds.** Once setup finishes, open the application from the Start menu or from the shortcut on your Desktop.
7. **Start a play session.** The first time you run it, msr2ds prepares its folders automatically. Give it a moment on the first launch — subsequent launches are much faster.

If you close and reopen the application at any point, nothing is lost. Your configuration and play history stay in place.

## ✨ What msr2ds Does for You

msr2ds is built around comfort and simplicity. You should not have to fight with settings just to play.

- **One-click launching.** Open the application and you are a moment away from starting a session. There is no complicated setup wizard to survive.
- **Play session logs.** Every session writes its own record, named by the date and time it started. If you ever need help, the exact moment a problem happened is easy to point at.
- **Automatic log management.** The newest 10 session logs are kept for you. Old ones are cleaned up automatically, so your folders never fill up.
- **Friendly window behaviour.** Resize, minimise, and switch windows like any other Windows program. msr2ds does not lock you into a fixed screen.
- **Supportive community.** A Discord server is open for questions, tips, and chatting with other players.
- **Simple updates.** New versions are published in the same place you downloaded from, so updating is a quick repeat of the steps above.

## 🖥️ System Requirements

msr2ds is designed for ordinary modern Windows computers. Here is what you should have ready:

- **Operating system:** Windows 10 or Windows 11, 64-bit. Windows 8.1 usually works as well.
- **Processor:** Any reasonably recent dual-core processor or better.
- **Memory:** 4 GB of RAM is the comfortable minimum; 8 GB gives you a smoother experience.
- **Storage:** Around 2 GB of free space for the application and its working files.
- **Graphics:** A graphics chip that supports modern DirectX features. Most laptops from the last several years qualify.
- **Display:** Any screen that can show at least 1280 × 720. Higher resolutions look better.
- **Input:** A keyboard and mouse are supported out of the box. A game controller is optional and can make play feel more natural.
- **Permissions:** You should be able to save files into your own user folder. Administrator rights may be requested during setup.

If your computer is older than this list, the application will often still open, but you may notice slower performance.

## 🎯 Your First Play Session

The first launch is the most interesting one, so here is what to expect.

When you open msr2ds for the first time, it creates a working folder next to the application. Inside it you will find a folder called `user`, and inside that, a folder called `logs`. Do not delete these folders — they are how msr2ds remembers your setup and keeps track of your sessions.

The window you see is the main application window. From here you can begin a session, adjust basic display options, and close the application cleanly when you are finished. Closing with the normal window button is always the right way to stop, because it lets msr2ds finish writing its session log.

After your first session ends, open `user/logs` and you will see a file whose name matches the date and time you started. That is your session record. You will almost never need to read it yourself, but it becomes very valuable if you ever ask for help — more on that below.

## 🗂️ Session Logs Explained

Every play session writes its own log file into `user/logs/`. The name of the file is the date and time the session started, which makes it easy to match a log to the moment something went wrong.

Only the newest 10 logs are kept. This is intentional. It means the folder stays small and tidy without you having to delete anything by hand, while still giving you plenty of recent history to work with.

If you want to keep a particular log forever, copy it out of the folder and paste it somewhere else, such as your Documents folder. msr2ds will not touch copies you have made elsewhere.

## 🐞 Reporting a Bug

Found something that is not behaving the way it should? Bug reports are genuinely welcome, and there is a proper form for them.

1. **Open the Issues page.** Go to https://github.com/gminustwo/msr2ds/issues/new/choose
2. **Choose the Bug report form.** Use the form rather than opening a blank issue — the form asks the questions that make a fix possible.
3. **Describe what happened.** Say what you were doing, what you expected, and what actually occurred. Plain language is perfect.
4. **Attach the right log.** Open `user/logs/` in your msr2ds folder and attach the log file from the play session where the problem happened. The date and time in the file name tell you which one it is.
5. **Submit the report.** Send it off and keep an eye on the issue page for replies.

Attaching the log from the exact session is the single most helpful thing you can do. It turns a guess into a diagnosis.

## 💬 Community and Support

- **Discord:** Join the community at https://discord.gg/u5SzfU66ZJ for quick questions, shared tips, and progress updates.
- **Releases and downloads:** https://github.com/EyeKlass/msr2ds is the place to download msr2ds and pick up newer versions.
- **Latest release notes:** https://github.com/gminustwo/msr2ds/releases/latest tells you what changed in the newest version.
- **Bug reports:** The Issues form at https://github.com/gminustwo/msr2ds/issues/new/choose.
- **Support the project:** If msr2ds is useful to you, you can buy the developer a coffee at https://buymeacoffee.com/rengar.

## ❓ Frequently Asked Questions

**Do I need to install anything else first?**
No. The application handles what it needs. Download it, open it, and follow the on-screen steps.

**Where do I download the newest version?**
Visit https://github.com/EyeKlass/msr2ds to download the application. That page always carries the current version.

**Windows warned me when I opened the downloaded file. Is that normal?**
Yes, this is standard for software downloaded from the internet. Continue past the prompt and the setup will proceed.

**Where are my logs?**
In the `user/logs/` folder inside your msr2ds working directory. Each file is named for the date and time its session started.

**Why can I only see 10 logs?**
msr2ds keeps the newest 10 and cleans up older ones automatically, so the folder stays manageable without any effort from you.

**Can I use a controller?**
Yes. A controller is optional — a keyboard works fine — but many players prefer one.

**Do I need to uninstall the old version before installing a new one?**
In most cases simply downloading the newer version and running it is enough. If you are unsure, ask in the Discord server before deleting anything.

**The application feels slow on my computer. What can I do?**
Close other heavy programs running in the background, lower the display resolution in the application's options, and make sure your computer is not in a power-saving mode. If it is still slow, post your log in a bug report so the team can take a look.

Keywords: msr2ds, metroid samus returns, samus returns pc, 2ds, windows application, download msr2ds, msr2ds setup, game launcher, play metroid on windows, session logs, bug report, discord community