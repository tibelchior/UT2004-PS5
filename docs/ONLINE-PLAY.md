# Playing online

The PS5 version can join the community servers. You need your own UT2004 CD key. Offline play (bots) needs no key.
The port does not include a key and does not create one.

## 1. Get your key

**If you own the game:** use the key that came with your copy.

**If you don't have a key:** [OldUnreal](https://www.oldunreal.com/downloads/ut2004/full-game-installers/) maintains
UT2004 with Epic's permission and offers a full game installer for PC. Install it, then look up the key it set up:

- Windows: open the Registry Editor and read the `CDKey` value under
  `HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Unreal Technology\Installed Apps\UT2004`
- Linux: open the `cdkey` file in the game's `System` folder

## 2. Put it on the PS5

1. On your computer, create a plain text file named `cdkey`, with no extension (not `cdkey.txt`).
2. Type the key on the first line, as `XXXXX-XXXXX-XXXXX-XXXXX`. No spaces, quotes or other text.
   Save as plain text (ANSI or UTF-8 **without** BOM).
3. Copy the file to `/data/homebrew/PPSA99803/data/cdkey` on the console.
4. Start the game. The key is picked up at every start.

## 3. Join a game

Open **Join Game** from the main menu and pick a server. Downloading a map or package you don't have can take
a while the first time.

## Problems

Look in `/data/homebrew/PPSA99803/data/ut2k4.log`:

| Log line | Meaning |
| --- | --- |
| `[ps5-launch] CD key file taken from the data folder` | The file was found. This does not mean servers accept the key. |
| `[ps5-launch] no .../cdkey` | The file is missing or in the wrong place. |
| `[ps5-launch] CD key file could not be copied` | The file is empty or could not be read. |

Keep your key private. Servers use it to identify you, so anything done with it, including a ban, counts against you.
