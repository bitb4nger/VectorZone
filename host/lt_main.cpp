// Runs LinkTest/LinkTest.ino in the PC harness: the shim calls gameSetup() and
// gameLoop(), the sketch has setup() and loop(). See run_linktest.sh.
void setup();
void loop();
void gameSetup() { setup(); }
void gameLoop() { loop(); }
bool vzAuto;   // the game test pilot flag the shim sets; unused here
