#pragma once
// Serves the built-in map picture to the game on this PC only.
namespace MapServer
{
    int Start();   // the port it listens on, or 0 if it could not be opened
    int Hits();    // how many times the picture has been sent
}
