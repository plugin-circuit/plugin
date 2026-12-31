# Plugin Circuit closed beta

Plugin Circuit is a plugin that loads other plugins from an online store into your DAW. Thank you for testing it.

## You need

- a Mac with Apple Silicon (M1 or newer) and macOS 11 or newer; so far we tested on macOS 26 only
- a DAW that runs natively, not with Rosetta (Finder > Get Info > "Open using Rosetta" is off)
- your invite: `PC-` and five groups of five characters. It's yours alone, please don't pass it on.

## Install

1. Quit your DAW and open `PluginCircuit-<version>-mac-arm64.pkg`.
2. Choose the formats your DAW uses: CLAP, VST3, Audio Unit. The two apps work without a DAW.
3. Start the DAW. If it doesn't list Plugin Circuit, let it scan for plugins again.

There are three plugins: **Plugin Circuit Synth** for instrument tracks, **Plugin Circuit FX** for audio and **Plugin
Circuit MIDI** for note effects. A new version is installed over the old one. Copies in your own plug-in folders
(`~/Library/Audio/Plug-Ins`) stay: Settings > Support says if there are any, as your DAW may use those instead.

## Enter your invite

Open Plugin Circuit. It asks for the invite where the store will be; Settings (the sun-like icon) > Invite has the same
field. One time is enough for all DAWs on this Mac. The invite is kept in a file only your user account can read, and is
sent to our store only.

If it says "Your invite isn't valid": check for typos, then ask us for a new one. After many wrong tries the store makes
you wait 15 minutes. Plugins you have downloaded and your projects work without the store, without internet and without
a valid invite.

## If a plugin stops

A plugin that stops doesn't take your DAW along. Your session keeps the settings it last saved, and **Retry** loads the
plugin with them. If it stops again, **Default settings** starts it without them; the session keeps the old ones until
you change something in this window. Changes made only with the DAW's own knobs don't count there: change something in
this window to keep the new settings. The same goes for a session whose settings the plugin didn't take.

## Known limits

- The first time a plugin loads it is translated for your Mac. Big ones take some seconds.
- In the Build view you can write and play your own plugins, but not publish them to the store.
- Links to the store open in your browser, which asks for the invite once, too.
- Some plugins can't save files, use the clipboard or open links yet.
- Spiral303 doesn't find the user presets that an earlier version of Plugin Circuit kept for it. The settings in your
  DAW's sessions aren't affected.
- With VoiceOver, pressing a link or an export button in a plugin's own window (VO-Space) may not open the link or the
  save dialog: the press doesn't reach us as a click. Go to it with Tab and press Enter, or use VO-Shift-Space.
- Intel Macs, DAWs under Rosetta, Windows and Linux aren't part of this beta. On Windows, saving files from a plugin's
  own window is untested.
- It's a beta: keep a copy of projects you care about, and bounce tracks before you update.

## Something is wrong?

Settings > Support > **Save report** makes a text file and shows it in the Finder. It has the versions of Plugin Circuit,
macOS and your DAW, your settings, the names of your downloaded plugins and recent messages. It leaves out your invite,
file paths, mail addresses and the computer's network name. Nothing is ever sent by itself: read the file, then send it to the person who invited you, and add

- what you did, what you expected and what happened
- the name of the plugin and of your DAW

If the DAW crashed, macOS keeps a crash report, too: Console app > Crash Reports, or `~/Library/Logs/DiagnosticReports`.
It may contain names of folders on your Mac, so look at it before you send it.

## Where things are

In `~/Library/Application Support/Plugin Circuit` (Finder > Go > Go to Folder):

| | |
| --- | --- |
| `packages` | downloaded plugins; Settings > Cache deletes them safely |
| `compiled` | their translation for your Mac; made again when needed |
| `data` | what the plugins saved, such as presets |
| `logs`, `reports` | the messages, and the reports you saved |
| `settings.json`, `invite.json` | your settings and your invite. Don't send `invite.json` to anybody. |

## Uninstall

Open `Uninstall Plugin Circuit.command` in `/Library/Application Support/Plugin Circuit`. It asks for your password, and
whether to delete your downloaded plugins, settings and invite, too. Projects that use Plugin Circuit will miss it.

## Licences

Plugin Circuit is free software (AGPL-3.0). The licences of everything in it and the address of the source code are in
`/Library/Application Support/Plugin Circuit/Licences`.
