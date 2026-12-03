# Known Issues & Compatibility

SZNS RDR is currently an early public preview.
Below are some things to be aware of before testing.

## Device compatibility

Development and testing have primarily taken place on
the Lenovo Legion Tab Gen 3 (Snapdragon 8 Gen 3).

Preliminary testing on the Samsung Galaxy S26 using
a RADV Xclipse driver showed encouraging performance,
although some graphical issues were present.

That preliminary testing used an earlier experimental
build. Compatibility with other devices and chipsets
is currently unconfirmed.

## Performance

Native 60 FPS is the target, but performance will vary
depending on your hardware, GPU driver, resolution
and gameplay scenario.

Some fluctuations may occur during initial shader
compilation or more demanding areas of the game.

## Temperatures

Thermal Savings mode is designed to improve efficiency
without bypassing the device's existing thermal
protection mechanisms.

Please fully close and relaunch SZNS RDR after changing Thermal Savings so that the CPU scheduling policy is applied from startup.

Temperatures will naturally vary depending on the
device, ambient conditions, charging behaviour
and performance settings.

During development, USB connections and the system
screen recording interface were found to affect CPU
scheduling and temperatures on certain occasions.

Extended thermal qualification remains incomplete.

## Graphics and GPU drivers

Some GPU drivers may cause graphical corruption,
black screens or compatibility issues.

If you encounter graphical issues, please try an
alternative compatible driver and report which
driver you were using.

## Frame generation

Frame generation is optional. I'd recommend testing
native performance with frame generation disabled
initially.

When reporting performance, please distinguish
between native FPS and frame-generated FPS.

## Saves

Although save functionality has been tested, backing
up important saves before installing future test
versions is recommended.

## Technical notes

The current build uses profile-guided optimisation
(PGO) and ThinLTO.

Eight existing PGO-related compiler diagnostics remain
unresolved. Comparative testing across 124 profiled
compilation units found no additional diagnostic
differences following profile sanitisation.

The strict PGO qualification gate was not fully passed.

The application has undergone targeted security
hardening and regression testing, but has not undergone
an exhaustive independent security audit.

## Feedback

If you encounter any issues, please feel free to report
them alongside your device model, chipset, Android
version, GPU driver and game settings.

Any feedback is appreciated.

[Return to README](README.md)

## Samsung Galaxy S26 / Xclipse GPU compatibility

Preliminary testing has shown encouraging performance on
Xclipse hardware. However, black checkerboard rendering
artefacts have been observed with the tested RADV driver
configuration.

GPU driver compatibility or GPU-specific rendering behaviour
may be responsible. The exact cause has not yet been isolated.

Snapdragon 8 Gen 3 remains the primary tested platform.
Feedback from other devices and GPU configurations is welcomed.
