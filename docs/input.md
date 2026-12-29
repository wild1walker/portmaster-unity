# Input

How a handheld's controls reach a Unity game on the Android player, and what a port sets when the
game's desktop build expected something the handheld does not have: a pad the game's input
library does not look for, a mouse, a keyboard.

## The pad

`ua_host` (runtime/host/input.c) opens each SDL2 GameController (the built-in pad, mapped by
`SDL_GAMECONTROLLERCONFIG`, which PortMaster's launchers set) and presents it to Unity as an
Android gamepad with the standard Android layout: KeyEvents `KEYCODE_BUTTON_A/B/X/Y/L1/R1/L2/R2/
THUMBL/THUMBR/START/SELECT/MODE` and joystick MotionEvents with `AXIS_X/Y` (left stick),
`AXIS_Z/RZ` (right stick), `AXIS_HAT_X/Y` (d-pad), `AXIS_LTRIGGER/RTRIGGER` and `AXIS_BRAKE/GAS`.
An InputDevice with those motion ranges is registered for it; `UA_PAD_NAME` sets the name Unity
sees (libraries that pick a layout by name, Rewired among them, know e.g.
`Xbox Wireless Controller`). A joystick MotionEvent the game does not handle becomes DPAD
KeyEvents, as Android's own fallback does (Unity's legacy input always handles it; the log names
the answer once, and again if it changes). A control that sticks or is missed:
[below](#a-control-that-sticks-is-missed-or-comes-late).

`UA_INPUT_SCRIPT` presses buttons at given times for unattended tests (docs/runtime.md); without
a real pad it registers a virtual one that looks the same. `UA_INPUT_CLOCK=frames:<fps>` counts its
times (and `input.req`'s) in presented frames, `<fps>` a second, instead of seconds: an emulator's
run, whatever its speed, then gets each press at the same frame (with the data's maximum timestep
fixed, at the same moment of the game).

### Buttons by position

The face buttons always work by position, as on an Xbox pad: `a` is the bottom one (jump and confirm
in most games), `b` the right, `x` the left, `y` the top. That is how SDL's GameController mapping
names them and how the Android player sends them. Handhelds print the Nintendo layout's letters on
them (Anbernic, Miyoo, Powkiddy, TrimUI, the R36S family: B at the bottom, A on the right), so a game's
Xbox prompts name the wrong letter for each button. Fix the letters, never the positions:

**A port changes the game's button letters, never the control scheme** (the port's owner,
2026-11-08 and 2026-11-22). The game's bindings stay the game's, and the firmware's SDL map reaches
the game as the firmware sends it, muOS's own button layout setting included: a port does not
move an action to follow a letter, and does not rewrite a firmware's map. Only the prompts change,
to the letters printed on the buttons that do each thing. Cuphead's `Pad.Letters`
(`pad-prompts-android`) and Hollow Knight's `hk-pad-letters` are that: on a map by position, B
(Nintendo-lettered, at the bottom) or A (Xbox-lettered) jumps and the prompt names it so.

- Never set `UA_PAD_NAME` to a Nintendo pad's name to get Nintendo prompts. Input libraries swap a
  Nintendo pad's face buttons by letter: Hollow Knight's InControl (its Input System device, for any
  name with "switch" in it) made the bottom button its Action2 and the right one Action1, so the
  right button jumped and confirmed. ua_host logs a warning for such a name (`[input] UA_PAD_NAME
  "..." names a Nintendo pad`). Name an Xbox pad (`Xbox Wireless Controller`, or the name `port
  check` suggests).
- Show the handheld's letters with the game's own button pictures: a patch that picks the game's
  Nintendo glyphs while the buttons stay where they are (asmpatch's `hk-pad-letters` for Hollow
  Knight; Cuphead's own `pad-prompts-android`). Such a patch reads `UA_PAD_LETTERS`: unset, or
  anything but `xbox`, the Nintendo layout's letters; `xbox` the game's Xbox letters, for handhelds
  printed like an Xbox pad.
- The firmware's SDL map decides where `a` is, and the letters follow it. PortMaster's own maps
  are by position (its `mapper.py` turns EmulationStation's `b` into SDL's `a`), and so are Knulli's
  (checked on the RG34XX-SP). muOS has two maps for its pad and a setting for them: **Modern** by
  position, and **Retro**, its default, by the printed letters (`a` = the button printed A, on the
  right; `x` the top one), as in muOS's own menus and its other ports. On Retro the game's jump is on
  the right button, as muOS set it, and the game's own Xbox letters are the printed ones, so the
  Nintendo pictures named every face button wrongly (Hollow Knight's testers on the RG35XX H,
  2026-11-21: "A is B and B is A"; the Xbox answer was right). muOS links the map it uses to
  `/usr/lib/gamecontrollerdb.txt` and `/usr/lib32/gamecontrollerdb.txt`, which PortMaster's muOS
  `control.txt` reads as `$SDL_GAMECONTROLLERCONFIG_FILE`: `.../info/gamecontrollerdb/retro.txt` or
  `modern.txt` (since August 2025; before, `gamecontrollerdb_retro.txt` or `_modern.txt`; MustardOS
  `script/mux/sdl_map.sh`). A launcher shows the game's own letters on Retro, after reading the
  setup's answer:

  ```sh
  [ "$CFW_NAME" = muOS ] && case "$(readlink "$SDL_GAMECONTROLLERCONFIG_FILE" 2>/dev/null)" in
    *retro.txt) export UA_PAD_LETTERS=xbox ;; esac
  ```

  Hollow Knight's launcher does (2026-11-22). Swapping A/B and X/Y back in `SDL_GAMECONTROLLERCONFIG`
  instead, so that the bottom button jumps on Retro too, was tried the same day and dropped: it
  overrides a muOS setting. Not yet: Cuphead's launcher (`CUPHEAD_PROMPTS=xbox` there), and pmu's
  launcher templates (`setup-rs/templates/*/launcher.sh`, which `port_golden` covers).

## What the game reads

`tools/asmpatch` (`asmpatch --survey <Game>_Data/Managed`) lists the input stacks in the game's
own assemblies. On the Android player:

| stack | on the Android player | what a port does |
|---|---|---|
| legacy `UnityEngine.Input`: axes and buttons | Unity's Android joystick input: the game's Input Manager axes apply, joystick buttons are numbered the way the Android player numbers them (not necessarily as the desktop build's own platform did) | usually nothing; a game whose bindings are off needs its own remapping (its settings, or a port patch) |
| `Input.GetKey` (keyboard) | only from keyboard KeyEvents | `UA_KEYMAP` (below): pad buttons press keys |
| mouse (`GetMouseButton*`, `mousePosition`, `OnMouse*`, UI pointer events) | Android mouse MotionEvents | pointer mode, `UA_POINTER=1` (below) |
| touch (`Input.touches`) | Android touch MotionEvents | `UA_TOUCH=1` on a touchscreen or `UA_POINTER=touch` with a pad |
| [Rewired](https://guavaman.com/projects/rewired/) | decides its platform from the desktop build's compile-time symbols, so it looks for the desktop's input APIs (Linux: libudev) and leaves the Android pad unused | `asmpatch` `rewired-android` (via `pmu android-data --asmpatch`): Rewired runs as on Android, reading pads through Unity's input. android-data always adds the `Joy<j>Axis<a>` axes it reads (`--rewired-joysticks`). Its UI input module (`RewiredStandaloneInputModule`) needs nothing: it reads Unity's mouse and touches as Unity's own module does (below) |
| InControl | chooses device profiles at run time from `Utility.GetPlatformName()` and the pad's name (below). Linux/macOS builds read `SystemInfo.operatingSystem`; Windows builds compile `GetWindowsVersion()` and never match Android profiles without patching | `asmpatch` `incontrol-android` (Windows builds, and Bluetooth Xbox One trigger axes 6/7) + `UA_PAD_NAME` that an Android profile knows (`asmpatch --survey` lists them), e.g. `Xbox Wireless Controller` or `Microsoft X-Box 360 pad`; opt-in `incontrol-no-keyboard` if L1/R1/L2/R2/Start flicker prompts to keyboard |
| Input System package (`Unity.InputSystem.dll`) | the engine's Android backend reports keyboards, mice and touchscreens in the package's common formats (they work as they are) and pads as Android game controllers, for which the package has layouts only in Android builds: a desktop build's copy has its own platform's (Linux: SDL) | `asmpatch` `inputsystem-android` (below): the pad is a `Gamepad`. The player setting "Active Input Handling" decides whether the legacy stack runs too |
| soft keyboard (`TouchScreenKeyboard`, UI `InputField` / `TMP_InputField` on Android) | Unity opens its input dialog (`UnityPlayer.showSoftInput`) | nothing: ua_host's on-screen keyboard (below) |
| Unity UI (uGUI) menus made for touch | the `EventSystem` moves and submits with the Input Manager's axes (arrows, the left stick, Submit, Cancel), but only from a selected button, and a touch game never selects one | `UA_UI_NAV=1` (below), IL2CPP players |

## The Input System package: `inputsystem-android`

On the Android player the engine's input backend (the one the package reads) reports a pad as
interface `Android`, device class `AndroidGameController`, with state format `'AGC '`: the
pressed Android key codes as bits from byte 0 (`KEYCODE_BUTTON_A` = bit 96) and the
MotionEvent axes as 48 floats from byte 28 (`AXIS_X` at 28, `AXIS_HAT_X` at 88). Keyboards
(`'KEYS'`), mice and touchpads (`'MOUS'`) and touchscreens (`'TSCR'`) come in the package's common
formats, whose layouts every build has. A desktop build's `Unity.InputSystem.dll` lacks the
Android layouts (the package compiles them only into Android and editor builds), so the pad is
an unsupported device: no `Gamepad.current`, no gamepad bindings, no UI navigation with
`InputSystemUIInputModule`.

`asmpatch`'s `inputsystem-android` patch (tools/asmpatch) puts calls to the package's own public
`InputSystem.RegisterLayout(json)` at the end of `InputSystem.PerformDefaultPluginInitialization`,
where the package registers its platform support. The layouts are written in the package's
JSON layout format from the player's state format above (no package code is used): they extend
the package's `Gamepad` layout and place each of its controls, so the pad is a `Gamepad` with
`buttonSouth/East/West/North` = A/B/X/Y, the shoulders, stick presses, Start/Select, both sticks
(`AXIS_X/Y`, `AXIS_Z/RZ`; Android's y axes point down and are inverted), the triggers
(`AXIS_BRAKE`/`AXIS_GAS`) and the d-pad from `AXIS_HAT_X/Y` (ua_host's pads report these axes).
A pad with Microsoft's USB vendor id (0x045E) becomes an `XInputController` (Xbox glyphs), as
the package's Android support makes it, where the build has that class. For games whose
`.inputactions` bind `<XInputController>/...` directly or check `device is XInputController`
for glyphs on handhelds with other USB vendor ids, opt-in `inputsystem-xinput`
(`--with=inputsystem-xinput`) upgrades `AndroidGamepadForPlayer` to extend `XInputController`
(which inherits from `Gamepad`) so every Android pad matches both `<Gamepad>` and
`<XInputController>`. They match by interface
and device class, so the package versions 1.0-1.8 take them the same way (the patch fails, and
changes nothing, if `PerformDefaultPluginInitialization` or `RegisterLayout(string, string,
InputDeviceMatcher?)` is missing). Not covered: pads without `SOURCE_GAMEPAD` (Android
joysticks) and sensors, which ua_host does not present.

```sh
pmu android-data ... --asmpatch "/path/to/asmpatch --only=inputsystem-android"
```

## InControl

Newer InControl (Hollow Knight 1.5 on Unity 6) reads pads through the Input System package
when its native input is off: `InputManager` adds `NewUnityInputDeviceManager`, which makes an
InControl device of every Input System `Gamepad` and reads its controls (`dpad.left.isPressed`,
`leftStick`, `buttonSouth`). There the pad's name does not matter and `inputsystem-android`
(above) does. Older InControl (and newer with that manager left out) reads pads through Unity's
legacy joystick input and picks a device profile for each joystick at run time: profiles name
the platforms they apply to (`IncludePlatforms` / `SupportedPlatforms`, compared with
`Utility.GetPlatformName()`) and the joystick names they match (`JoystickNames` or a matcher's
`NameLiteral`, and patterns). Linux and macOS builds read `SystemInfo.operatingSystem` (which
says Android on the Android player), so they run their Android profiles unchanged; **Windows**
builds compile `#if UNITY_STANDALONE_WIN` into `Utility.GetPlatformName()` calling
`GetWindowsVersion()`, which never reports Android. `asmpatch`'s default-on `incontrol-android`
patch replaces `GetWindowsVersion()` with `UnityEngine.SystemInfo.get_operatingSystem()` (and
remaps `XboxOneBluetoothAndroidUnityProfile`'s Left/Right Trigger from `Analog(12)`/`Analog(11)`
to `Analog(6)`/`Analog(7)` for Unity's Android player); opt-in `incontrol-no-keyboard` disables
`UnityKeyboardProvider` when Android's Shift/Alt/Return fallback keys for shoulder/trigger/Start
buttons switch a game's HUD prompts to keyboard. What also matters is the pad's name
(`Input.GetJoystickNames()`, the InputDevice name ua_host reports): a name no Android profile
matches makes the pad an *unknown controller* (raw buttons and axes, not InControl's Action1-4,
bumpers, sticks), so the game's bindings do nothing. ua_host's pads have the standard Android
layout of an Xbox pad, so a port sets the name of InControl's Xbox Android profile:

```sh
UA_PAD_NAME="Microsoft X-Box 360 pad"     # InControl's Xbox360AndroidProfile (also matches /360/)
```

Which name: the one `port check` suggests. With asmpatch built it reads the Android profiles the
game's own InControl has (`asmpatch --survey`) and picks one with the Xbox layout (often
`Xbox Wireless Controller`); without asmpatch it falls back to the example above, which older
InControl versions know. Both give the same buttons; the survey's is the one this game's copy of
InControl is known to have.

`asmpatch --survey <Managed>` lists the Android profiles of the game's own InControl (read from
its profile classes, old constructor style and newer `Define()` style) with the names they
match, Xbox profiles first, and suggests the first name.

## The on-screen keyboard

When a game opens Unity's soft keyboard (`TouchScreenKeyboard.Open`; UI `InputField` and
`TMP_InputField` do so on Android when selected), the Android player calls
`UnityPlayer.showSoftInput`, and Unity's Java side opens a dialog with a text field over the
IME. runtime/jni/up_softinput.c is that dialog: the field holds the game's text with the caret at
the end, the character limit (as Android's `LengthFilter`, in UTF-16 units) and the input type's
characters (the number and phone pads' `DigitsKeyListener`/`DialerKeyListener`), and reports
every change to libunity as the dialog of the player's version does: the text
(`nativeSetInputString`), the selection (`nativeSetInputSelection`, 2018.4+), done or cancelled
and closed (`nativeSoftInputClosed`/`Canceled`/`LostFocus`), the keyboard's visibility and area
(`nativeSetKeyboardIsVisible`, `nativeSetInputArea`, 2019.4+). The game's own updates
(`setSoftInputStr`, `setSelection`, `setCharacterLimit`, `setHideInputField`, `hideSoftInput`)
change the field as they change the dialog.

ua_host (runtime/host/osk.c) is the IME: while the game's keyboard is open it draws a keyboard
and the field at the bottom of the screen and the pad types:

| control | |
|---|---|
| d-pad, left stick | move over the keys (held: repeats) |
| A | press the key |
| B | delete (held: repeats) |
| X | space |
| Y | shift; twice: caps lock; three times: off |
| L1 / R1 | caret left / right |
| Start | done (the dialog's OK: the game gets the text) |
| Select | cancel (Back: the game keeps its old text) |

The keys: letters with shift, a symbols page (`?123` / `ABC`: all of ASCII), space, backspace and
Enter (a newline in a multi-line field, else done); number and phone pads for the game's numeric
keyboard types (the sign and decimal point only where the type allows them). Letters are
capitalised where the field's input type asks for it (Unity's name and social types), a
password field shows `*`, and a game that hides its input field (`shouldHideMobileInput`) gets
the keyboard without the field. The pad is the keyboard's while it is open: the game sees a
centred pad, and buttons held from before reach the game when released; pointer mode's cursor is
hidden. Nothing changes for a game that never opens its keyboard: nothing is drawn, no input is
taken, no memory is allocated.

The keyboard is drawn like pointer mode's cursor, over Unity's frame right before the swap: on a
GLES 3 context it is rendered on the CPU when it changes, uploaded to a texture of its own and
copied with one `glBlitFramebuffer` (an sRGB window gets an sRGB texture, so colours stay
right); on GLES 2 or a multisampled window it is drawn with scissored clears. The GL state used
is restored. It is in `<root>/shot.req` screenshots (`UA_OSK_SHOTS=0`: not). The font is the
public-domain misc-fixed 6x13 (runtime/host/osk_font.h, made by pmu-dev fontgen).

Switches: `UA_OSK=0` (no on-screen keyboard: the field stays open for a hardware keyboard),
`UA_OSK=done` / `UA_OSK=cancel` (answer every keyboard at once, as OK or Back would: for ports
where text entry does not matter; with `done` the game keeps the text it offered),
`UA_OSK_SCALE=<n>` (glyph scale; default screen height / 240).

## A hardware keyboard

With an SDL window (`UA_DISPLAY=sdl`), SDL's key events reach ua_host. While the game's soft
keyboard is open they type into its field, as into Android's dialog: text as typed, Backspace,
Delete, the arrows, Home, End, Enter (done, or a newline in a multi-line field) and Escape
(cancel). With `UA_KEYBOARD=1` they also reach the game as an Android keyboard while no soft
keyboard is open (KeyEvents from a `Hardware Keyboard` device, `SOURCE_KEYBOARD`, US layout, the
modifier keys' meta state): `Input.GetKey`, the Input System's `Keyboard`. Off by default, so a
handheld whose buttons appear as keyboard keys does not press them twice. (With Mali fbdev,
`UA_DISPLAY=fbdev`, there are no SDL key events.)

## Touchscreen

Set `UA_TOUCH=1` in the port's runtime environment to pass SDL finger events to the Android
player. This is off by default. The game keeps receiving pad input. A game with a touch joystick
can use it directly. The host does not draw a joystick or turn touches into pad buttons.

SDL must expose the touchscreen and the game view must fill the window. The host maps the
whole window to Android view pixels. It tracks up to ten contacts and cancels a gesture when
the window loses focus or the host's on-screen keyboard opens. If the port also sets
`UA_POINTER=touch`, the pad cursor takes precedence to keep the two gesture streams separate.

Tested taps and dragging on an RG Rotate running PlorpOS with SDL Wayland. Multiple contacts
were tested with synthetic SDL events.

## Pointer mode

For games whose menus (or whole game) want a mouse. Off unless the port sets `UA_POINTER`; with
it off nothing below sends an event or draws a pixel. runtime/host/pointer.c, switches in
docs/runtime.md.

- **Movement.** The left stick and the d-pad (`UA_POINTER_MOVE`) move a cursor: the stick
  progressively (radial dead zone 0.15, half deflection = a quarter of the speed), the d-pad at a
  quarter of the speed, full speed after 0.8 s held; full speed is `UA_POINTER_SPEED` (1.2) screen
  heights per second. The controls the pointer uses are taken from the game (the pad's
  MotionEvents carry zeros for them); everything else stays the pad's.
- **Buttons.** `UA_POINTER_BUTTONS` (default `a:left,b:right`) press mouse buttons; those pad
  buttons no longer reach the game as pad buttons. `UA_POINTER_SCROLL=rstick` turns the right
  stick into the wheel. `UA_POINTER_TOGGLE=<button>` switches pointer mode off and on at run time,
  for games that want the mouse in menus and the pad in play.
- **Events: mouse, not touch, by default.** With mouse MotionEvents (`SOURCE_MOUSE`,
  `TOOL_TYPE_MOUSE`; `ACTION_HOVER_MOVE` while no button is held, `ACTION_DOWN`/`MOVE`/`UP` with
  the button state while one is, `ACTION_SCROLL` for the wheel, a registered `Virtual Mouse`
  InputDevice) Unity's Android player keeps `Input.mousePosition` on the cursor between clicks,
  so hover works: `OnMouseOver`/`OnMouseEnter`, UI highlight states, tool tips, and the cursors
  games draw themselves at the mouse position. Touch events (`UA_POINTER=touch`) put a finger down
  only while the button is held: Unity simulates the mouse from it (`Input.simulateMouseWithTouches`)
  and the UI's input module handles touches, so clicks work, but nothing follows the cursor in
  between, and there is no right button or wheel. Touch is for a game that reads only
  `Input.touches`.
- **The start position** (`UA_POINTER_START`, the screen's centre) is sent as a hover when Unity
  starts, and again once Unity has presented its second frame. Unity's Android player empties its
  queue of input events when it sets up its input (in its first frame) and when it is unpaused
  (ua_host resumes it at start), so the first hover never arrives: Unity's mouse stays at (0,0),
  the bottom left corner, and the first motion's delta (the `Mouse X` / `Mouse Y` axes, Rewired's
  mouse axes, a game cursor moved by them) is measured from there, so a game's own cursor jumps
  towards the top right corner. Unity's delta for a frame is its last mouse event's, so the second
  hover is a pair, half a pixel beside the cursor and then on it: Unity's mouse lands on the cursor
  with a delta of half a pixel, and the first motion moves a game's cursor by what the pointer
  moved (Baldi's launcher, whose cursor reads the mouse from its first frame, in the rig).
- **The cursor.** ua_host draws an arrow (scaled with the screen, `UA_POINTER_SIZE`) over Unity's
  frame in the swap hook, right before `eglSwapBuffers`, with scissored `glClear`s only: no
  shader, texture, buffer or vertex state of Unity's is touched, and the five states the clears
  use (scissor test and box, clear colour, colour mask, draw framebuffer, rasterizer discard) are
  restored. Screenshots (`<root>/shot.req`) are taken before it is drawn, so frame comparisons see
  the game's picture; `UA_POINTER_SHOTS=1` puts it in them. Games that draw their own cursor at
  the mouse position: `UA_POINTER_CURSOR=0`. `UA_POINTER_HIDE=<s>` hides it when idle.
- **Scripts.** `UA_INPUT_SCRIPT` takes `ptr=<x>/<y>` (fractions of the screen if written with a
  `.`, else pixels) to put the pointer somewhere; scripted buttons and sticks go through pointer
  mode like the pad's own, so `"60:ptr=0.5/0.74 75:a~1.5"` clicks there (hold a click for more
  than a frame: the emulated rig draws a frame in about 0.3 s).
- **UI input modules.** Unity's `StandaloneInputModule` and Rewired's `RewiredStandaloneInputModule`
  (its source edition compiles it into `Assembly-CSharp`; it replaces Unity's on the game's
  EventSystem) both read `Input.mousePosition`, the mouse buttons and `Input.touches`, and hit-test
  the UI at that position, so pointer mode clicks the uGUI elements either serves; both leave the
  mouse alone while the game has locked the pointer (`Cursor.lockState = Locked`). One difference
  on Android: `Input.touchSupported` is true there (desktop players report false), and Rewired's
  module with its "Allow Mouse Input If Touch Supported" setting off then takes only touches: such
  a game wants `UA_POINTER=touch`.

### Games with their own cursor

Some games draw a cursor of their own and move it themselves: they lock and hide the system
pointer (`Cursor.lockState = Locked`, `Cursor.visible = false`), add the mouse's motion (and often
a stick's) to the cursor's position each frame, and hit-test their UI at that position with their
own raycast; their buttons are not uGUI `Selectable`s, and the EventSystem's input module, which
ignores a locked pointer anyway, never clicks them. Baldi's Basics Classic Remastered is one: its
launcher's `CursorController` moves the cursor by Rewired actions (`CursorX`/`CursorY` from the
left stick, `CursorXDelta`/`CursorYDelta` from the mouse's motion), raycasts the canvas at it,
and presses the button under it on `MouseSubmit` (the left mouse button or the pad's A). Pointer
mode's position does not reach such a cursor, and neither do touches (a touch is a click
wherever the game's cursor is); the mouse's motion does, one screen pixel per pixel. So:

- the pad: without `UA_POINTER` the game's own controller support moves its cursor (Baldi: left
  stick, A clicks). This is the usual answer;
- or `UA_POINTER=1 UA_POINTER_CURSOR=0`: the stick moves the game's cursor through the mouse's
  motion and the pointer buttons click, with no second cursor drawn. ua_host's hidden pointer
  still stops at the screen's edges: a game cursor that moves one pixel per pixel inside the
  screen reaches all of its area, one with a sensitivity setting below 1 may not.

`asmpatch --survey` reports the pattern (a pointer lock, and a UI hit test outside an input
module at a position not read from the mouse or a touch): "verdict: likely its own cursor". A
lock alone is usually mouse look.

### The Input System's `Mouse.current`

On the Android player the Input System has a `Mouse` only while Android reports one: without
pointer mode a handheld has none, and `Mouse.current` is null. Desktop code that reads it with
no null check (`Mouse.current.position.value` in an `Update`, as Hey, Listen!'s cursor and
companion do) then throws a NullReferenceException every frame and never sees a click; pointer
mode presents an Android mouse, which the Input System takes as its `Mouse`. `asmpatch
--survey` counts the reads of `Mouse.current` / `Pointer.current` and names the methods that use
the value without testing it (no branch on it, no `?.`, no comparison with null of the local it
is kept in): "used with no null check in <n> methods (...)", and the verdict "needs a mouse".
`pmu port check` then suggests `UA_POINTER=1` even where the game also selects UI elements
for pad navigation; a game that hides the system cursor and draws its own also wants
`UA_POINTER_CURSOR=0`.

## Keys from the pad

`UA_KEYMAP=<button>:<key>,...` (e.g. `start:escape,x:space,select:tab,up:up,down:down`) turns pad
buttons, the d-pad's directions (`up`, `down`, `left`, `right`) and the left stick's (`lup`, `ldown`,
`lleft`, `lright`: past half way) into keyboard KeyEvents from a registered `Virtual Keyboard`
(`SOURCE_KEYBOARD`), for games that read `Input.GetKey`. Mapped controls no longer reach the game
as the pad's. Two controls may press the same key (`left:left,lleft:left`): it goes down with the
first and up with the last, and a key that passes from one to the other in one event stays down. Works with or without pointer mode. Keys: `a`-`z`, `0`-`9`, `f1`-`f12`, `escape`,
`enter`, `space`, `tab`, `backspace`, `delete`, `up`, `down`, `left`, `right`, `shift`, `ctrl`,
`alt`, `pageup`, `pagedown`, `home`, `end`, `insert`, `minus`, `equals`, `comma`, `period`,
`slash`, `grave`, `back` (Android's back key, which Unity reads as Escape).

### Pad buttons that Unity also reports as keys

Unity's Android player turns some gamepad buttons into keyboard keys as well as joystick buttons. Unity
2017.4 on ua_host, read with `Input.GetKey` (a test build that logged every true answer): A, B, X, Y give
joystick buttons 0 - 3 only; L1 gives LeftShift and button 4, R1 RightShift and button 5, L2 LeftAlt and
R2 RightAlt (no button: the triggers are axes), Start Return and button 10; Select also moved Blasphemous
to the keyboard. Libraries that poll the keyboard through `Input.GetKey` then see a key pressed: Rewired's
keyboard controller does, and Blasphemous's `InputManager` switched its main input to the keyboard (its
prompts to keyboard glyphs) at every press of those buttons and back at the next stick or face button.
A port whose players have no keyboard turns Rewired's own "Disable Keyboard" platform option on with
asmpatch's opt-in `rewired-no-keyboard` (`android_data.asmpatch = ["auto", "rewired-no-keyboard"]`):
Blasphemous then stays on the pad's glyphs (RG34XX-SP, Knulli and muOS: no switch over ten buttons). Not for
ports that send keys themselves (`UA_KEYMAP`, `UA_KEYBOARD`, the on-screen keyboard): Rewired's keyboard
maps would ignore those too.

### Select on Rewired's Android Xbox map

ua_host sends the pad's Select (SDL's Back) as `KEYCODE_BUTTON_SELECT`, which Unity 2017.4's Android player
reports as joystick button 11 and no key. Rewired's map for `Xbox Wireless Controller` on Android
(MicrosoftXboxOne, its variant "Xbox One S Controller (orig fw)": A - Y buttons 0 - 3, LB 4, RB 5, the stick
buttons 8 and 9, Menu 10, as Unity numbers them) reads none of that: it takes View as `KeyCode.Escape`, what
Unity reports for `KEYCODE_BACK`, which an Xbox pad's View button sends on Android. So in Blasphemous Select did
nothing (no pause, so no game options) until `UA_KEYMAP=select:back` sent it as that Back key: the map opens
with its Game Options (the game's Pause action), Start still opens the inventory, and the prompts stay the pad's
with `rewired-no-keyboard` on (a key a joystick map reads is the joystick's element, not the keyboard
controller's; Knulli, 2026-11-19). Read a Rewired game's map before choosing: `HardwareJoystickMap` objects in
the data (the Rewired Input Manager's `ControllerDataFiles`), their Android variants matched by the pad's name.

## Menus made for touch

Unity UI (uGUI) already moves between buttons and presses them from the Input Manager's default
axes (Horizontal and Vertical: the arrow keys and the left stick; Submit: Enter or the pad's A;
Cancel: Escape or B), but only from a selected button. A game made for touch never selects one,
so the pad does nothing in its menus. `UA_UI_NAV=1` (runtime/host/uinav.c): whenever nothing is
selected, or the selected object is no longer active (its panel was hidden), ua_host selects the
topmost interactable button on screen (then the leftmost), and the game's own `EventSystem` does
the rest, with its own highlight. A tap (pointer mode) still selects what it taps. It runs on
UnityMain after each frame, at most every 0.1 s, through the API libil2cpp exports
(`il2cpp_runtime_invoke` on `EventSystem.current`, `currentSelectedGameObject`,
`SetSelectedGameObject`, `Selectable.allSelectablesArray`, `IsInteractable`): IL2CPP players only.
The log names each selection (`[ui] selected "PlayButton"`). Slope (2022.3, IL2CPP): it selects
Play on the main menu, the Sound toggle on the settings screen and Play Again on the game-over
screen; the d-pad and the left stick press the arrow keys (`UA_KEYMAP`), which the game also
steers with.

## Handhelds without sticks

Many handhelds (the RG34XX-SP among them) have a d-pad and no analog sticks, and some games move
only with the left stick: their pad bindings give the d-pad other jobs, or none.

### The d-pad as the left stick: `UA_DPAD_STICK`

`UA_DPAD_STICK=1` makes the d-pad drive the left stick's axes (`AXIS_X/Y`) from launch, no button
needed. A diagonal is a stick pushed fully into it: 0.707 on each axis (length 1, as a real
stick's), so games that clamp or normalise the stick's vector move at the same speed in every
direction. A real left stick still works: its values reach the game while the d-pad is let go, the
d-pad's direction wins while it is held.

| value | what |
|---|---|
| `1` | every pad: the d-pad is the left stick and no longer reports as the d-pad (`AXIS_HAT_X/Y` stay 0, `UA_KEYMAP`'s d-pad directions and pointer mode's `dpad` see nothing) |
| `auto` | the same, only for pads whose SDL mapping has no left stick (it binds no `leftx`/`lefty`); a pad with sticks is left alone, so one port setting serves handhelds with and without sticks. `log.txt` says which: `[input] pad 0: ... no left stick in its mapping` and `pad <n> has no left stick: the d-pad drives it` (a handheld whose mapping names sticks it does not have needs `1`). The launchers `port new` writes make `auto` `1` (`auto,both`: `1,both`) wherever PortMaster's `device_info.txt` says `ANALOG_STICKS=0`. A handheld running another model's firmware (an RG SP, no sticks, on RG34XX-SP firmware, whose model has sticks) reports that model's sticks and cannot be told apart at launch: give the port a setup question that sets `UA_DPAD_STICK=1`. `UA_INPUT_SCRIPT`'s virtual pad counts as a pad with sticks |
| `both` (`1,both`, `auto,both`) | the d-pad drives the left stick and still reports as the d-pad: for games whose menus navigate with the d-pad while play moves with the stick, when nothing in play is bound to the d-pad alone (every press would do both) |

A game's d-pad still reaches menus that read the d-pad keys Android synthesises from unhandled
joystick events (the fake UnityPlayer's `synthesize_dpad`, from the hat or else the left stick past
half travel), with or without `both`.

With `UA_DPAD_STICK` set, `UA_DPAD_SWAP=<button>` (below) turns it off and on instead of swapping:
one press and the d-pad is the d-pad again (for the game's own d-pad bindings: switching weapons,
quick items), the next and it drives the left stick again. Keys held at the switch are let go and
the pads' axes are sent again. A port sets it in `port.toml`:

```toml
[runtime]
UA_DPAD_STICK = "auto"
UA_DPAD_SWAP = "select"     # optional: the button that gives the d-pad back
```

### Swapping the d-pad and the left stick: `UA_DPAD_SWAP`

`UA_DPAD_SWAP=<button>` (e.g. `y`): each press swaps the d-pad and the left stick, and the next
swaps them back. Whatever one of them did (`UA_KEYMAP` directions, pointer mode's cursor, the
game's own axes) the other does then, so on a d-pad-only device the d-pad can play the game and
move the cursor in menus (Slope: arrow keys in play, the cursor in its touch-only menus). Keys held
at the swap are let go and the pads' axes are sent again. The button itself no longer reaches the
game.

### The pad bindings survey

`asmpatch --survey` reads a game's default pad bindings where they are in its code: InControl's
`PlayerAction.AddDefaultBinding(InputControlType)` (and `AddDefaultBinding(new
DeviceBindingSource(InputControlType))`), each call's action named by the field or property loaded
before the constant (`GameActions.Left`) and the control by the game's own `InputControlType`
enum (the numbers differ between InControl versions; InControl's examples compiled into a game are
left out). It lists every binding by control, the actions bound to the left stick, to the d-pad and
to the right stick, those the right stick alone drives (a handheld without one cannot do them:
nothing stands in for an aim stick) and those the left stick alone drives, with a button for
`UA_DPAD_SWAP`: one of `select l2 r2 l1 r1 y x b a` (in that order) the game binds nothing to,
else the one whose actions other buttons of such a handheld also do, else the one with the
fewest actions (the swap button no longer reaches the game):

```
  pad bindings (InControl's default bindings, 47 in 33 actions):
    every binding, by control:
      DPadUp: GameActions.SelectUp, GameActions.DropItem
      ...
      RightStickUp: GameActions.AimUp
      Action1: GameActions.Interact
      LeftBumper: GameActions.DodgeRoll
      ...
    left stick: GameActions.Left, GameActions.Right, GameActions.Up, GameActions.Down, GameActions.SelectLeft, ...
    d-pad: GameActions.SelectLeft, ..., GameActions.GunUp, GameActions.DropGun, ...
    right stick: GameActions.AimLeft, GameActions.AimRight, GameActions.AimUp, GameActions.AimDown
    the right stick alone (no other binding): GameActions.AimLeft, GameActions.AimRight, GameActions.AimUp, GameActions.AimDown
  -> a handheld without a right stick cannot do those (...)
    the left stick alone (no d-pad binding): GameActions.Left, GameActions.Right, GameActions.Up, GameActions.Down
  -> UA_DPAD_STICK=auto (... its own bindings GameActions.GunUp, GameActions.DropGun need a UA_DPAD_SWAP=<button> ...)
  -> UA_DPAD_SWAP=l1 (L1: the game binds every button a handheld without sticks has; L1 only GameActions.DodgeRoll, which other buttons also do. ...)
```

`pmu port check` then suggests `UA_DPAD_STICK = "auto"` (or `"auto,both"` when every d-pad
binding is also a left stick one) and the `UA_DPAD_SWAP` button when it costs the game nothing
(else it names it and leaves the choice to the porter), notes the right-stick-only actions, and
`port new` drafts `[controls]` from the bindings, as the handheld labels its buttons (the game's
Action1, the bottom face button, is B on a Nintendo-layout handheld). button. Not read: Rewired's maps (they are in the game's data, not its code), the Input System's
action assets, the legacy Input Manager's axes, and bindings a game makes at run time.

## A control that sticks, is missed or comes late

Reported for Hollow Knight on several handhelds (a direction that goes on after the d-pad is let
go, a jump without its direction, "some input delay", worse in rooms that run slower). What is
known of the path, and how to see where an event went:

**The path.** The kernel's evdev pad -> SDL in `ua_host`'s main thread (Android's UI thread: it
runs Unity's jobs for that thread, then polls SDL, every 4 ms) -> Unity's input queue
(`nativeInjectEvent`) -> read by the game at the start of its next frame -> that frame through
Unity's render thread, the frame recorder's GL thread and the present thread to the screen. So a
press shows one to three frames after the game read it, and the delay grows with the frame time
(estimated, not measured: 40-60 ms at 50 fps, 70-120 ms at 33 fps, before the panel's own).

**An event in the same millisecond as the one before it was lost** (Hollow Knight, whose InControl
reads the Input System). Android times events in milliseconds (`getEventTime`), and Unity drops an
event whose time is not after the last one it took. A pad sends a button and a d-pad change made
together in one report, so ua_host sent the KeyEvent and the MotionEvent in the same millisecond:
the d-pad's change never reached the Input System's `Gamepad` until the pad's next event (the
jump let go) carried the whole state. A jump made with a turn went straight up; a release made
with a button press left the Knight walking. Two d-pad changes a millisecond apart lost the second
the same way. Measured on the BattleXP G350 in Dirtmouth with `UA_DUMP_HERO_INPUT` (below), 24
scripted turns and jumps: with the old times, 6 of the 6 d-pad presses made in the jump's
millisecond never reached the `Gamepad` in their 0.4 s, and two changes a millisecond apart lost
the second for 3-4 frames; with each event's time after the last, none of the 45 changes was lost,
each in the `Gamepad` in the first or second frame after it was sent. InControl and the hero
followed the `Gamepad` in every frame of both runs. The fake JNI now gives each event a time
past the one before (runtime/jni/unityplayer.c `event_ms`: at most a millisecond later than the
clock), and the jni tests check it (`R_EVENT_NOT_LATER`).

**Unity's legacy input does not lose an event it was given** (libunity 6000.0.61f1 armv7, legacy
input, read in its disassembly): a joystick MotionEvent is always queued and answered 1; at the next frame every
axis of that pad is set from the event, with no filter; a pad's DPAD KeyEvents set the hat axes.
ua_host therefore sends each change once and repeats nothing. Two things follow from "every axis
is set from the event": an axis pressed and let go between two frames is never seen by a script
(keys have `GetKeyDown`, axes have no such latch; InControl reads keys with `GetKey`, the state,
so the same holds for its buttons), and a frame that takes long (a `[hitch]` line) holds the
controls where they were for as long as it lasts: the game's `FixedUpdate` steps of that frame all
run with the input read at its start. Both are the game's, on any platform, and both show more
the slower the frames are.

**SDL and the keyboard focus.** SDL drops a pad's presses and its stick or hat moves away from
the centre (releases and centring pass) while it has a window without the keyboard focus, unless
`SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS` is set. ua_host sets it: the pad is the game's
whatever SDL thinks of the focus. (KMSDRM gives its window the focus when it makes it, so this is
a guard, not a known cause.) The log says when the window loses or gets the focus, and at the
start when no window has it.

**gptokeyb2 beside the game.** PortMaster launchers start it for the exit hotkey, so it reads the
same pad. In its source (PortsMaster/gptokeyb2, 2026-10): with a `[controls]` section in the
port's ini, even an empty one, it adds neither its hotkey layer nor the Start + d-pad down text
entry, maps no button (nothing is typed on its uinput keyboard), and grabs the pad for itself
(`EVIOCGRAB`) only where a config says `exclusive = true`. Each evdev reader has its own queue, so
its reading takes nothing from SDL's. A port's ini should therefore keep the empty `[controls]`
section, and never set `exclusive`.

**Seeing it.** In `port.env` (or the environment):

```sh
export UA_INPUT_LOG=1     # every pad button as SDL gave it, the key sent, Unity's answer; the axes sent
                          # whenever a stick, a trigger or the d-pad crosses half travel
```

```
[input] 41.203 f2051: dpleft down: d-pad
[input] 41.204 f2051: pad 0 axes: left 0.00 0.00 right 0.00 0.00 d-pad -1 0 triggers 0.00 0.00 -> 1
[input] 41.310 f2056: a down: key 96 -> 1
[input] 41.498 f2065: dpleft up: d-pad
[input] 41.499 f2065: pad 0 axes: left 0.00 0.00 right 0.00 0.00 d-pad 0 0 triggers 0.00 0.00 -> 1
```

`<seconds> f<frames shown>`: the seconds are the `[hitch]` lines' (from the first frame). `-> 1`
is Unity's answer (1: taken). A press the player made that has no line never reached SDL (the
pad, its driver, another program holding it); a line with `not sent to the game` was taken by the
on-screen keyboard or pointer mode; lines in order with `-> 1` and a game that still did not
follow mean the game read them late or not at all, which the second switch shows from the
game's side (Mono games):

```sh
export UA_DUMP_INPUT='joystick 1 analog 4,key:joystick 1 button 0'
```

(A game whose InControl reads the Input System, Hollow Knight's among them, never asks these:
use the third switch.)

```sh
export UA_DUMP_HERO=0.001 UA_DUMP_HERO_INPUT=1   # Hollow Knight: each frame, every layer of its input
```

Each frame's hero line (`UA_DUMP_HERO`, docs/runtime.md) then ends with what each layer of the game's
input held: the Input System's `Gamepad.current` (d-pad x and y, the south button), InControl's
`moveVector` (the game's `HeroActions`) and `HeroController.move_input`:
`[dump] t 80.98 Knight (54.123, 9.408) camera (54.12, 12.31) at 80.977 pad 0 0 a 1 move 0 0 input 0`.
Line the `at` times up with the `[input]` lines' (the same clock) to see which layer lost a
change: a change sent but still not in `pad` two frames later was lost before the Input System;
`pad` right and `move` wrong, by InControl; `move` right and `input` wrong is the game's own logic,
as on PC (it ignores the pad while the Knight cannot act).

The legacy switch: each frame it asks `UnityEngine.Input` what a script would get, `Input.GetAxisRaw(<name>)` or,
with `key:`, `Input.GetKey(<name>)`, for up to 8 names, and logs each crossing of half travel
(`[dump] input 41.221 f2052: "joystick 1 analog 4" 0 -> -1`), after the frame that read it: a
send's line is followed by the probe's one or two frames later (Hollow Knight in the emulator,
scripted d-pad and B: every send answered so, none missing). The names are the game's own:
InControl reads `joystick <n> analog <m>` and `joystick <n> button <m>` (its Xbox Android
profile: analogs 4 and 5 are the d-pad, button 0 is A); another game's are in its Input Manager.
A name Unity does not know is dropped with a line. It makes a string per name and frame: a test
aid, not for a release.

Always logged, a few times each, without either switch: `the UI thread was away <n> ms` (more
than 50 ms between two polls once frames are shown: pad events waited that long before Unity got
them), an event from a joystick that is not an open pad, a pad that went away, the window's
focus changes, and Unity's answer to joystick MotionEvents whenever it changes.

The scripted and virtual pads (`UA_INPUT_SCRIPT`, `input.req`) enter after SDL, and benches start
`ua_host` without the launcher: a bench can show what Unity and the game do with an event, never
what the pad, SDL or gptokeyb2 did before. For those, the log of a player's own run is the
evidence.

## Tests

- `runtime/host/test/pointer_test.sh` (`ARCH=arm64` too): pointer.c against stand-ins for the
  runtime and a fake libGLESv2 window: what each scenario sends and takes (off, mouse, touch,
  keymap, keymapstick, swap, toggle; the start position sent again, once, after Unity's second frame, as a half-pixel
  pair), the cursor's pixels, Unity's GL state kept, nothing at all with the switches off;
  `UA_DPAD_STICK` (`dstick`: the d-pad as the stick, its diagonals of length 1, a real stick while
  the d-pad is let go, the swap button giving the d-pad back and the axes sent again;
  `dstickauto`: `auto,both` on a pad with sticks and one without).
- `runtime/jni/build.sh`: every injected event's time after the one before (a key and a d-pad
  change in the same millisecond, as one pad report gives them), in every Unity version shape.
- `runtime/jni/build.sh`: libunity's view of a mouse MotionEvent (source, action, tool type,
  button state, `isButtonPressed`, the wheel axis, its InputDevice) in every Unity version shape.
- `runtime/host/test/pointer_test.sh` also runs `test_osk` (osk.c against a stand-in field and the
  fake GL): nothing taken or drawn while no keyboard is open; typing with the pad (focus moves,
  every button, shift and caps, the symbols page, Enter, repeats, buttons held from before);
  the picture on the copy path, with scissored clears on GLES 2 and on a multisampled window,
  Unity's GL state kept; the number and phone pads, auto-capitalisation, a hidden field;
  `UA_OSK=done|cancel|0` and a hardware keyboard.
- `runtime/jni/build.sh`: the soft keyboard in every Unity version shape: the natives each
  version's dialog calls, in order, for showing, typing (a two-byte character, the caret, the
  character limit), the game's own text and selection, done, cancel, lost focus, the game hiding
  it, the number and decimal pads' filters, a password and a multi-line field, and a pause.
- `tools/asmpatch/build.sh test`: the Rewired patch on fake Rewired assemblies; the survey's
  InControl Android profiles on fake profile classes of both styles; the Input System
  patch on a fake `Unity.InputSystem` (built with Cecil, no package code): the layouts it
  registers on every return, parsed and checked against the player's state format; already
  applied, an Android build of the package, missing methods.
  The survey's InControl pad bindings on a fake action set (a stick-only action, one bound through
  a `DeviceBindingSource`, a d-pad-only one, InControl's example left out) and its `UA_DPAD_STICK`
  suggestion. The survey's pointer verdicts on fake games: a cursor of its own (Rewired's UI input module and
  demos, an asset's examples, the game's own input module and a hit test at the mouse's position
  not counted), mouse look, and pointer-driven menus; `Mouse.current` dereferenced at once and
  through a local (no null check) against tested uses (a branch on it, `?.`, a local compared
  with null).
