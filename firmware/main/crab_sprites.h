/*
 * The crab, as editable pixel art. Every sprite is CRAB_W x CRAB_H.
 *   '.' transparent   'o' shell   'd' shell shadow   'w' eye white   'k' pupil
 * tools/preview_crab.py renders these to a PNG so you can see edits without
 * flashing the board.
 */
#pragma once

#define CRAB_W 18
#define CRAB_H 14

/* Claws resting low: idle, waiting for its next job. */
static const char *const CRAB_REST[CRAB_H] = {
    "..................",
    "..................",
    "..................",
    "..................",
    "......w....w......",
    "......k....k......",
    "......o....o......",
    "....oooooooooo....",
    ".o.oooooooooooo.o.",
    "o..oooooooooooo..o",
    "oooodoooooooodoooo",
    ".oo.dddddddddd.oo.",
    "...o.o.o..o.o.o...",
    "..o.o.o....o.o.o..",
};

/* Both claws up: something needs you. */
static const char *const CRAB_UP[CRAB_H] = {
    "o..o..........o..o",
    "o..o..........o..o",
    "oooo..........oooo",
    ".oo............oo.",
    "..o...w....w...o..",
    "..o...k....k...o..",
    "...o..o....o..o...",
    "....oooooooooo....",
    "...oooooooooooo...",
    "..oooooooooooooo..",
    "..oodoooooooodoo..",
    "...dddddddddddd...",
    "..o.o.o....o.o.o..",
    ".o.o.o......o.o.o.",
};

/* Working: the resting crab with its right claw snipped open for a moment.
 * Deliberately small: a busy crab should not pull the eye like an alert. */
static const char *const CRAB_SNIP[CRAB_H] = {
    "..................",
    "..................",
    "..................",
    "..................",
    "......w....w......",
    "......k....k......",
    "......o....o......",
    "....oooooooooo...o",
    ".o.oooooooooooo.o.",
    "o..oooooooooooo...",
    "oooodoooooooodoooo",
    ".oo.dddddddddd.oo.",
    "...o.o.o..o.o.o...",
    "..o.o.o....o.o.o..",
};
