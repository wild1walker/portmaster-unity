// Pointer mode (UA_POINTER) and pad -> keyboard keys (UA_KEYMAP), see pointer.c
#pragma once
int  pointer_init(int width, int height, int *next_id);  // before up_start: reads the switches, registers
                                                         // the virtual mouse/keyboard; 1 if pointer mode is on
int  pointer_enabled(void);                     // pointer mode configured and currently on
void pointer_start(void);                       // after up_start: the first hover position
void pointer_frames(unsigned long presented);   // UI thread, every poll: frames Unity has presented
                                                // (the hover again once Unity takes input events)
int  pointer_key(int keycode, int down);        // a pad button (Android keycode): 1 if taken (click, key, toggle)
void pointer_axes(int slot, float *v);          // a pad's axes in input.c's order (lx ly rx ry hx hy lt rt):
                                                // takes the cursor's controls (zeroed for the game)
void pointer_pad(int slot, int has_left_stick); // a pad opened: whether its mapping has a left stick
                                                // (UA_DPAD_STICK=auto)
int  pointer_axes_changed(void);                // 1 once after the pads' axes changed meaning (a
                                                // UA_DPAD_SWAP press): input.c sends them again
void pointer_warp(double x, double y, int fraction);   // UA_INPUT_SCRIPT ptr=<x>/<y>
int  pointer_touch(int ev, long long tid, long long fid, float nx, float ny); // ev: 1=down, 0=move, 2=up; 1 if routed to mouse
void pointer_touch_cancel(void);                // cancel active touch-as-mouse contact (focus lost / OSK)
void pointer_tick(void);                        // UI thread, every poll: moves the cursor, sends events
void pointer_draw(void);                        // render thread, right before the swap
int  pointer_in_shots(void);                    // UA_POINTER_SHOTS: draw before screenshots too
