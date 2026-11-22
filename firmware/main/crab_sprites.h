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

/* Working: left claw up, right claw down ... */
static const char *const CRAB_WORK_A[CRAB_H] = {
    "o..o..............",
    "o..o..............",
    "oooo..............",
    ".oo...............",
    "..o...w....w......",
    "..o...k....k......",
    "...o..o....o......",
    "....oooooooooooo..",
    "...ooooooooooooo.o",
    "..oooooooooooooo.o",
    "..oodoooooooooddoo",
    "...ddddddddddddd.o",
    "..o.o.o....o.o.o..",
    ".o.o.o......o.o.o.",
};

/* ... and the other way round, legs shuffled. */
static const char *const CRAB_WORK_B[CRAB_H] = {
    "..............o..o",
    "..............o..o",
    "..............oooo",
    "...............oo.",
    "......w....w...o..",
    "......k....k...o..",
    "......o....o..o...",
    "..oooooooooooo....",
    "o.ooooooooooooo...",
    "o.oooooooooooooo..",
    "oooodoooooooooddoo",
    "o..dddddddddddddd.",
    "...o.o.o..o.o.o...",
    "..o.o.o....o.o.o..",
};
