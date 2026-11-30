#### TempleOS on a smartphone (Samsung Galaxy S9+)



TempleOS is the life's work of one man, Terry A. Davis (1969–2018). Starting in 2003, he spent more than ten years writing all of it, alone and full-time: the boot loaders, the kernel, the file system, the window manager, the editor and its hypertext document format, the graphics, the games, the music program, and HolyC, the dialect of C that everything is written in. HolyC's compiler is also the shell, so whatever you type at the prompt is compiled to machine code and run. As his FAQ puts it, TempleOS "executes no code not written by me at any time except for a few BIOS calls for configuration".

In 1996 Terry began having severe manic episodes, and he was later diagnosed with schizophrenia. He came to believe that God had told him to build a temple, and this operating system, called J Operating System, LoseThos and SparrowOS along the way, is that temple. "TempleOS is God's official temple," says its Charter. Its limits are deliberate: 640x480 in 16 colors, a single voice of sound, no networking, every program running in ring 0 with nothing off limits, and at most 100,000 lines of code, so that one person can learn the whole thing. The Charter sums it up:

> The vision is the same usage model and niche as the Commodore 64 -- a non-networked, simple machine where programming was the goal, not just a means to an end.

His illness also made him paranoid and often hostile online, and it made his last years hard; for a while he was homeless. He died in August 2018, at 48. He called himself the smartest programmer who ever lived. Whatever you make of that, very few people could have built what he built on their own. His community keeps TempleOS available at [templeos.org](https://templeos.org/).


TempleOS as the phones whole operating system. Samsung's bootloader starts it on the bare ARM processor, with no Android, no Linux and no emulator underneath. HolyC is still the language: the command line compiles what you type into ARM machine code and runs it. The screen sits at the top of the phone, 640x480 in 16 colors, as wide as the panel, with black where TempleOS normaly has white. At the bottom there's an on-screen keyboard with F1 to F12, two big mouse buttons, scroll buttons and a joystick for the pointer. Touch drives the mouse too. The power key locks the phone, the volume keys set the brightness, and TempleOS's one voice of sound plays on the vibration motor. While it starts you get the logo with the sword swaying and Terry's hymn *Risen*.

<img src="screenshot.png" width="360" alt="TempleOS on the S9+: its screen, black with white lettering, at the top, the keyboard at the bottom">

## Using it

Hold the phone upright. TempleOS takes the top 1440x1080 of the 1440x2960 panel, so each TempleOS pixel is 2.25 of the panels. The keyboard is at the bottom in TempleOS's colors and font: F1 to F12 on top, ten keys across like any phone, and the keys only a PC has in the rows above and below the letters. In between are big **L-Click** and **R-Click** buttons on the left, **↑** and **↓** for the wheel next to them, and a joystick with a white knob on the right. Push it and the pointer goes that way, faster the further you push, slowly near the middle for small targets. What is white in TempleOS is black here, and what is black is white (why, under [Not quite Terry&#39;s compiler](#not-quite-terrys-compiler)).

| Do this                                                      | and you get                                                                                                                                                                                  |
| ------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Tap the TempleOS screen                                      | a left click there; drag to drag. A tap above the picture is on its top line, where TempleOS's menu is                                                                                       |
| The joystick                                                 | moves the pointer. Hold **L-Click** with one finger and push the joystick with another to drag                                                                                         |
| **L-Click**, **R-Click**                         | the mouse buttons, where the pointer is. A right click in a `Dir` listing runs the file                                                                                                    |
| **↑**, **↓**                                   | the mouse's wheel: a step a tap, on and on while held. It scrolls the window under the pointer, if that window is the one being typed in                                                     |
| **Pad**, or the Bixby button                           | touchpad mode: your finger moves the pointer, a tap clicks, tap-then-drag drags. Better for small targets, and at this size most are. Again to switch back                                   |
| **Shift**, **Ctrl**, **Alt**, **Fn** | one tap: applies to the next key. Two quick taps: stays on. One more tap: off                                                                                                                |
| **Fn** + arrows                                        | Home, PgDn, PgUp, End                                                                                                                                                                        |
| Volume up / down                                             | the screen brighter or darker, in ten steps. Scroll with **PgUp** and **PgDn** instead                                                                                           |
| Power, short press                                           | screen off and locked; press again for the lock screen, then swipe to the right across it to unlock. Nothing else unlocks it                                                                 |
| Volume down, on the lock screen                              | what the kernel found in the phone and has counted since it started. A photo of it is the bug report                                                                                         |
| Power, hold 1.5 s                                            | Power off, Restart, Cancel (no Download: for Odin, start download mode with the keys, from switched off): tap one, or step with Volume down and choose with Volume up. Power closes the menu |
| Volume down + Power for 7 s                                  | the phone's own forced restart, which always works                                                                                                                                           |

The lock screen and the power menu work with the keys alone, in case the touchscreen doesn't. The screen also locks after two minutes without a touch or a note. The lock screen fills in over about three seconds with words in TempleOS's bright colors, picked at random from `God/Vocab.DD`, and starts again at the top when full. TempleOS's logo sits in front of them, with "TempleOS" in the middle of the screen. Under the words are the battery's charge and, on QEMU, the time. The volume keys dim the screen by drawing every color darker. Ctrl+Alt+C breaks a program that hangs, even `while(TRUE);`, as it does on a PC. Typing is TempleOS's: `Dir;`, `"Hello";`, `Ed("::/Doc/HelpIndex.DD");`, and F1 for help.

The top line shows the battery's charge after the CPU load, like `Bat:87%`, read every 10 seconds. It is the fuel-gauge chips own number. Android stretches that a little so a worn battery still reaches 100, so the number here can be a few percent lower. Nothing warns when it runs low, the phone just goes off at empty.

A green dot behind the number means current is flowing into the battery. With a cable in, the kernel switches the charger on. Android switches it off as it shuts down, and until something switches it on again the phone only runs from the cable, with the battery neither filling nor emptying. Charging is slow on purpose:

- From a wall charger at most 0.8 A goes into the battery, which fills it in about five hours.
- From a computer's port the phone takes 0.475 A in all, and the lit screen uses most of that. Lock the screen to charge from a computer.
- The kernel can't read the battery's temperature, which Android uses to stop charging in frost and in heat. Don't charge a phone that runs TempleOS below 5 °C or in the sun.
- Wireless charging isn't set up.

After Samsung's own logo comes TempleOS's boot screen: the logo, its sword swaying and the gulls flapping, the kernel's lines under it, and *Risen* on the vibration motor for 11 seconds. It stays until the hymn is over and TempleOS is ready, whichever comes later; a touch ends the hymn early. The melody is written the way `Play()` writes music (`hymn` in `kernel/phoneui.c`) and plays two octaves lower than the recording, where the motor is loudest (`HYMN_OCTAVES`). Samsung's logo comes from Samsung's bootloader, before TempleOS starts, so TempleOS can't stop it. `build.py` makes `build/no-Samsung-logo.tar` and `build/Samsung-logo-back.tar`; flash either in Odin's **BL** slot, only on a phone whose download mode shows `B:17`. The files hold Samsung's pictures, so they stay out of git.

Sound comes from the vibration motor. TempleOS has one voice, a square wave, which a PC plays on its speaker; here `Snd()` makes the motor swing at the note's frequency. The motor is built to swing near 160 Hz, so expect notes around that to shake the phone and the others to be a quiet buzz. Nobody has heard it on a phone yet. A locked phone is silent. `VIB_DUTY` in `kernel/s9.c` is how hard the motor is driven.

## What works and what doesn't

In QEMU it boots to TempleOS's desktop with Terry's start screen and status line in about 10 seconds. HolyC, the editor, the documents, the window manager and the demos and games that don't use x86 assembly all run. Tests in `build.py` type HolyC on the on-screen keyboard, break a `while(TRUE);` with Ctrl+Alt+C, and lock and unlock with the power key.

On the real phone it does the same, as far as I've tried it.

Not done:

- **No sound from the speakers.** They sit behind Samsung's ABOX audio processor, which needs firmware, a codec and two amplifiers. There's no drivers for any of that, so `Snd()` plays on the vibration motor.
- **Nothing is saved.** The files live in RAM and the phone's flash (UFS) has no driver, so everything is gone at power-off.
- **The clock is wrong.** The real-time clock is in the power-management chip, which has no driver; the time starts at the moment the image was built.
- **One CPU core of eight.** No Wi-Fi or cameras either. TempleOS never had networking.
- **Slow charging only.** No fast or wireless charging, and nothing watches the battery's temperature.
- **Nothing x86.** Inline x86 assembly, port I/O, the PC speaker and the hard disk installers can't work on an ARM phone.

## Not quite Terry's compiler

Terry's HolyC compiler only produces x86-64 code, and his kernel is x86 assembly talking to PC hardware. Neither can run on an ARM phone. This port uses [Aiwnios](https://github.com/aiwnios/Aiwnios) by nrootconauto, a HolyC compiler and runtime for ARM that carries an adaptation of TempleOS V5.03's HolyC sources. Underneath it runs a small kernel written for this port.

What you see is TempleOS's: its window manager, documents, font, palette and the square-wave `Snd()`. Where Aiwnios's copy looks diffrent from TempleOS V5.03, `build.py` puts Terry's version back. Each change is listed in `SOURCE_CHANGES` with its reason, checked against the ISO in this repo:

| Aiwnios shows                                              | Changed back to TempleOS's                             |
| ---------------------------------------------------------- | ------------------------------------------------------ |
| one maximized terminal                                     | two terminals side by side, each listing its directory |
| "Aiwnios Help Guide" on the start screen, no version title | `Doc/Start.DD` from the ISO, with "TempleOS V5.03"   |
| `Vol:` in the status line                                | `Mem:` and the CPU load, as in TempleOS              |
| key plug-ins with lost CP437 characters                    | `HomeKeyPlugIns.HC` from the ISO                     |

One thing is added that TempleOS never had, because a phone needs it: the battery's charge on the top line, with a green dot while it charges (`BatPercent` and `BatCharging` in HolyC).

And one thing looks different on purpose: black instead of white. The standard palette has its black and white exchanged, so windows, documents and drawings are black where they were white. The other 14 colors stay. Three small changes keep the rest readable: window lettering, TempleOS's dark blue, is white because dark blue can't be read on black; the top line's white lettering and the window borders' black lettering keep their colors.

Differences that remain: the boot drive is `T:` with Aiwnios's file layout (`Src/` holds what TempleOS keeps in `Kernel/`, `Compiler/` and `Adam/`), and with one core there are none of the Seth tasks TempleOS runs on the others.

## Installing

Only for the **SM-G965F** and **SM-G965F/DS** (Exynos 9810). The US, Canadian and Chinese S9+ (SM-G965U, U1, W, 0) have a Snapdragon processor and different hardware, so this won't start on them.

1. Back up the phone. Unlocking wipes it.
2. Unlock the bootloader. Under Settings, About phone, Software information, tap Build number seven times. Then turn on Developer options, OEM unlocking. Switch off and start Download mode (step 3); if its warning screen offers "Device unlock mode", hold Volume Up there to unlock. This wipes the phone and trips Knox for good: no more Samsung Pay or Secure Folder. Set the phone up again and connect it to the internet. If Download mode still shows `KG STATE: Prenormal`, Odin will refuse the image; wait and reconnect until it doesn't.
3. Flash with Odin (Samsung's flashing tool for Windows, 3.13 to 3.14.1; the 3.14.4 going around is a modified copy). Put the phone in Download mode: switched off, hold Volume Down + Bixby + Power until the warning screen appears (on some firmware it is Volume Down + Bixby while plugging in the cable), then press Volume Up. Use a USB cable that carries data. Click AP and choose one of these:
   - `TempleOS-S9plus-recovery.tar` puts TempleOS in the **recovery** partition, and Android stays. Untick Auto Reboot in Odin's options and press Start. When Odin shows PASS, hold Volume Down + Power until the screen goes dark, then at once hold Volume Up + Bixby + Power until TempleOS appears. If Android starts first, stock firmware can put its own recovery back and you have to flash again.
   - `TempleOS-S9plus-boot.tar` puts TempleOS in the **boot** partition. The phone then starts TempleOS whenever its switched on, and Android doesn't start until you flash its boot image back.
4. Getting Android back: choose Download in TempleOS's power menu, or start Download mode with the keys. Then flash Samsung's firmware for your phone with Odin, or just its `boot.img` (the boot variant) or a recovery such as TWRP (the recovery variant).

Writing only the boot or recovery partition can't make the phone unusable. Download mode lives in the bootloader, which this never touches.

If something goes wrong on the phone, the screen says where. The kernel's own lines stay on the boot screen, under the logo, until TempleOS draws its desktop, so a phone that gets no further shows how far it got; a crash shows `TempleOS kernel panic` with the registers. The lock screen (Power twice) lists what the kernel found in the phone; Volume Down brings it back. A photo of either is the best bug report.

## Building it

You need Python 3.8+, [QEMU](https://www.qemu.org/) (`qemu-system-aarch64`), and Zig as the C compiler (`pip install ziglang`).

```sh
python build.py              # build everything, test it in QEMU, write the two .tar files
python build.py --run        # try it in a QEMU window: the mouse is the finger, the PC keyboard works too
python build.py --selftest   # only the kernel's own test
```

The first run fetches Aiwnios at a fixed commit and the official TWRP image for the S9+ (hash-checked), then compiles the kernel and Aiwnios for ARM. `HCRT2.BIN` can only be compiled by running HolyC on ARM, so `build.py` boots the kernel in QEMU with Aiwnios's bootstrap compiler, which takes about 30 seconds. Then it writes the images and tests them.

The tests run the phone image's own kernel, taken back out of the boot image, with two seperate words of its header changed: one picks QEMU's drivers, the other lets the test collect the files TempleOS wrote. They check that the boot screen comes first and stays until the hymn has played all 59 notes, that the desktop appears black with the keyboard under it, that the volume keys dim and brighten it, and that the power key locks and unlocks, a swipe to the left leaving the lock screen up and one to the right unlocking. They scroll a file in the editor, type HolyC on the on-screen keyboard, break a `while(TRUE);` with Ctrl+Alt+C and check the files the typed HolyC wrote.

QEMU has no Galaxy S9+, so the kernel's self-test brings a simulated one for the phone's drivers (`kernel/selftest.c`): the I2C lines with the touchscreen on them, the power chip behind the APM core's mailbox, and the MAX77705 for the battery gauge, charger and motor. The touch driver has to switch the controller's power on, read touches at the right places and stay quick when the controller hangs. The battery's charge has to come out as the gauge has it, and as no number at all when the gauge doesn't answer. The charger has to end up charging from the state Android leaves it in, take more from a wall charger than from a computer, and stay off when its settings can't be confirmed. The hymn has to keep `Play()`'s time: 59 notes in 32 beats at 170 a minute.

## How it works

- `kernel/` is the layer under TempleOS, about 3,700 lines of C. It relocates itself, drops from EL2 if it has to, and maps memory. It answers the Linux system calls that musl and Aiwnios make (files in RAM from a compressed tar in the image, memory, time, signals for the debugger and Ctrl+Alt+C), draws the screen, runs the phone interface (`phoneui.c`) and holds the drivers for QEMU (`qemu.c`) and the S9+ (`s9.c`). Everything runs at EL1 in one address space, like TempleOS's ring 0.
- `port/bm_aiwnios.c` replaces Aiwnios's SDL, pthreads and ptrace parts: screen updates, keyboard and mouse callbacks, sound, the one core and faults.
- `kernel/lockscreen.png` is the picture on the lock screen and the boot screen. `tools/lockanim.py` takes it apart into layers and renders the boot screen's 40 frames, the sword swaying and the gulls flapping; `build.py` stores the first frame and what changes from each frame to the next. For the lock screen it keeps the picture without its sky, each pixel 4x4, placed so the lettering is in the middle of the screen.
- `build.py` holds the build, the source changes, the boot image format and the tests. `tools/` reads the TempleOS ISO, names addresses in the kernel and reads screenshots.

The S9+ facts in `kernel/s9.c`:

|                |                                                                                                                                                                                                                                                                                                                                   |
| -------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Screen         | the bootloader's 1440x2960 framebuffer at `0xCC000000`, kept scanning out by writing `0x1281` to DECON_F + `0x70`. The panel's brightness is as the bootloader set it; the volume keys only draw darker colors                                                                                                              |
| Buttons        | GPIO: power gpa2-4, volume up gpa0-3, volume down gpa0-4, Bixby gpa0-6, all active low                                                                                                                                                                                                                                            |
| Touchscreen    | Samsung S6SY761 at I2C adress `0x48` on gpp1-4/gpp1-5, driven bit by bit; interrupt on gpa1-0                                                                                                                                                                                                                                   |
| Battery        | the MAX77705's fuel gauge at I2C address `0x36` on gpm14-0/gpm15-0, driven bit by bit like the touchscreen, only slower; register `0x06` (RepSOC) is the charge in 1/256 %                                                                                                                                                    |
| Charging       | the same chip's charger at `0x69`, registers `0xB3` to `0xC3` as Samsung's `max77705_charger.c` uses them, and its USB-C part at `0x25`, whose register `0x08` says whether the cable ends in a computer or a charger. Currents are `CHG_USB_MA`, `CHG_WALL_MA` and `CHG_BATTERY_MA`                            |
| Sound          | the vibration motor. The same chip's motor driver at `0x66` (register `0x10`: on, and a divider of 32 to 256) swings it once per that many periods of PWM timer 1 (`0x10510000`, output on gpp3-1), which counts the 26 MHz oscillator; the duty cycle, `VIB_DUTY`, is how hard. The motor's supply is switched by gpg1-7 |
| Boot image     | Android boot image, header version 0, page 2048, Samsung DTBH device-tree section                                                                                                                                                                                                                                                 |
| Load addresses | kernel at `0x80080000`; the stock device tree puts the ramdisk at `0x82000000`, so the kernel has to stay under 31.5 MB. That's why its file tree is zlib-compressed (`kernel/inflate.c` unpacks it)                                                                                                                        |

If taps land mirrored on a real phone, flip `TOUCH_FLIP_X`/`TOUCH_FLIP_Y` in `kernel/s9.c`.

## Credits

- **Terry A. Davis**, for TempleOS and HolyC.
- **nrootconauto** and contributors, for [Aiwnios](https://github.com/aiwnios/Aiwnios).
- Samsung's Exynos 9810 kernel sources as kept by [LineageOS](https://github.com/LineageOS/android_kernel_samsung_exynos9810). The mainline Linux device tree for the Galaxy S9, by Markuss Broks and Maksym Holovach. [uniLoader](https://github.com/ivoszbg/uniLoader) by Ivaylo Ivanov, for how the S9's screen is handed over. [TWRP](https://dl.twrp.me/star2lte/), whose image supplies the device-tree section. [postmarketOS](https://postmarketos.org/), for the S9+ notes.
- [musl](https://musl.libc.org/) and [Zig](https://ziglang.org/).

TempleOS and the code in this folder are public domain. The images also contain Aiwnios, argtable3, musl and parts of Zig's C library under their own licenses, in [LICENSES.txt](LICENSES.txt). The device tree inside the images comes from Samsung's GPL-2.0 kernel source.
