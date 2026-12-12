# MidiToQwerty
New and improved MTQ program for linux. 

# Setup on arch:

sudo pacman -S --needed base-devel alsa-lib

make

sudo modprobe uinput

echo uinput | sudo tee /etc/modules-load.d/uinput.conf

echo 'KERNEL=="uinput", MODE="0660", GROUP="input", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/99-uinput.rules

sudo usermod -aG input "$USER"    # then log out and back in

sudo udevadm control --reload && sudo udevadm trigger

# Testing

./miditoqwerty --list

./miditoqwerty --test     # click into said game, it plays a scale, sharps and the outer octaves

./miditoqwerty -v

# Common arguments:

-l, --list               list MIDI input ports and exit

-p, --port SPEC          connect to a port: 'client:port' or part of a client name (default: all hardware ports, hot-plug aware)

-c, --channel N          only listen to MIDI channel N (1-16), default all

-t, --transpose N        shift all notes by N semitones

-L, --layout 61|88       key layout of the piano (default 88)

--fold               fold out-of-range notes by octaves instead of dropping them

--sustain-key KEY    key held while the sustain pedal is down (default space,'none' disables the pedal)

# Velocity:

--min-velocity - N ignores notes softer than N.

--vel-keys f1,f2,f3,f4 - taps one key per velocity bucket before the note. This only helps if your game has hotkeys for velocity or volume; I don't know of one that does.

--vel-curve G - adjusts the velocity curve.

-v - prints each note with its velocity.

# Troubleshooting

88 Keys: The mapping covers A0 to C8. C2 to C7 is the virtual-piano row, with sharps as Shift plus the white key below and the 27 outer notes use the same row with Ctrl held.

If the outer octaves do not match, try --layout 61.

# If program misbehaves in Games:

Sharps playing as plain notes: raise --mod-hold.

Fast notes vanishing: raise --min-hold.

Repeated notes sounding once: raise --retrigger.


# Help

Input ./miditoqwerty --help - for more in-depth info.
