# VRAC user guide

VRAC Studio shrinks audio files to any size you choose and turns them back into WAV.
It runs on 64-bit Windows 11 and needs no installer.

## Install and start

1. Download [`VracStudio.exe`](../bin/VracStudio.exe) from the `bin` folder and save it anywhere, such as your Documents folder.
2. Double-click it. If Windows shows "Windows protected your PC", choose **More info**, then **Run anyway**. The warning appears because the program is not signed with a paid certificate.

To remove the app, delete the file. Your last settings stay in the registry under `HKEY_CURRENT_USER\Software\VRAC Studio`.

## Compress and decompress

One list handles both jobs: audio files are compressed and VRAC files are turned back into WAV.

![Files ready to process](images/ready.png)

1. Drag files or whole folders onto the window, or choose **Add files**. A folder adds every audio file inside it.
2. Next to **Compress by**, pick Ratio, Bit rate, Quality or Lossless, then set the amount. The line underneath says what to expect.
3. Results are saved beside each original. To save them elsewhere, choose **Choose folder**.
4. Choose the blue button at the bottom right. It becomes **Cancel** while files are running.

Your originals are never changed. If a file with the same name already exists, the new one gets a number, such as `Song (2).vrac`. **Run again** replaces only the results made in this session.

Right-click a finished file to show it in its folder or run it again.

## Files you can add

| Type | Extensions | Good to know |
|---|---|---|
| Uncompressed | .wav, .aif, .aiff | Up to 32-bit and 768 kHz |
| Lossless | .flac, .m4a (Apple Lossless) | Every sample is kept, including 24-bit |
| Already compressed | .mp3, .m4a, .aac, .mp4, .opus, .ogg, .wma | Compressing again loses a little more quality |

- Files must be mono or stereo. Surround files are refused.
- The ratio is measured against the uncompressed sound, not against the file you added. An MP3 at 128 kbit/s is already about 11:1, so a ratio of 11 won't make it smaller.
- Keep MP3, AAC and Opus files as they are unless you need VRAC. Going through a second lossy format never improves them.
- Decompressing always gives a WAV, whatever the file started as. Song titles, artwork and other tags are not carried over.

## Listen and compare

Select a finished file and choose **Listen and compare**. You can switch between the original and the compressed version while it plays, without losing your place.

![Blind test](images/blind-test.png)

- **Space** plays and pauses. **1** is the original, **2** is the compressed version and **3** is X in a blind test.
- **Start blind test** hides one of the two versions behind X. Say which one you think it is, and the app keeps score.
- Do at least 10 rounds. The app shows how often a guesser would score as well: under 5% suggests you really can hear a difference.

If you hear a difference, use a lower ratio and try again.

## Choosing a setting

Start with a ratio of 11 for everyday listening, and use Lossless for anything you want to keep as a master.

| You want | Choose | Start with | What you get |
|---|---|---|---|
| An exact copy | Lossless | no setting | The same WAV back, bit for bit. Test music shrank to 20–60% of its size. |
| High quality, smaller files | Ratio | 7 | About 200 kbit/s from CD audio |
| Everyday listening | Ratio | 11 | About 128 kbit/s from CD audio |
| Small files for speech or previews | Ratio | 25 | About 56 kbit/s from CD audio. Expect some audible loss. |
| A fixed data rate | Bit rate | 128 | The same rate for every file, averaged over its length |
| The same quality for every file | Quality | −6 | Noise held 6 dB below the estimated audible level. Sizes vary. |

- The ratio is an average. Difficult passages get more data and easy ones get less.
- At ratios of 4 and below, the app tries lossless first. If lossless already reaches your ratio, you get a lossless file.
- For Quality, lower numbers mean better sound and bigger files.
- The audible level comes from a model of hearing, not from listening tests. Trust your ears over the number.

## Command line

`vrac.exe`, also in the `bin` folder, does the same work for scripts and batch files. It reads WAV and raw PCM only.

| Command | What it does |
|---|---|
| `vrac -r 11 in.wav out.vrac` | Compress to 11:1 |
| `vrac -b 128 in.wav out.vrac` | Compress to an average of 128 kbit/s |
| `vrac -q -6 in.wav out.vrac` | Constant quality |
| `vrac -l in.wav out.vrac` | Lossless |
| `vrac -d in.vrac out.wav` | Decompress |
| `vrac -i in.vrac` | Show format, ratio and length |
| `vrac --raw 44100 16 2 -r 11 in.pcm out.vrac` | Compress headerless PCM: sample rate, bits, channels |

Unlike the app, the command line overwrites the output file if it already exists.

## Troubleshooting and limits

| Message or problem | What to do |
|---|---|
| A file was skipped | Its type is not supported. See Files you can add. |
| Surround sound is not supported | Convert the file to stereo first. |
| Windows media components are not installed | Windows N editions need the free Media Feature Pack for AAC, Apple Lossless and WMA. Add it in Settings, under Optional features. |
| The file is damaged or incomplete | The audio file itself is faulty. Copy or download it again. |
| Lossless mode needs integer PCM | The WAV uses 32-bit floating point. Use Ratio, Bit rate or Quality, or convert it to 24-bit. |
| Checksum mismatch, or file is truncated | The VRAC file was altered or only partly copied. Copy it again from the source. |
| Out of memory | Lossy compression needs about 90 MB of memory per minute of CD audio, and more at higher sample rates. Split very long recordings. |
| No sound in Listen and compare | Check that Windows has a working sound output, then reopen the window. |

- Other players cannot open VRAC files. Decompress to WAV to use the audio elsewhere, and keep a copy of the app with your archive.
- There is no partial recovery from a damaged VRAC file. Keep backups of anything important.
- AAC files can gain about 0.02 seconds of silence at the start, so albums that run without gaps may show a small one.
- WAV tags and markers are kept in lossless mode and dropped in lossy mode.
