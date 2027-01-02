#pragma once
// Serves the built-in pictures (map and icons) to the game on this PC only.
namespace MapServer
{
    int Start();   // the port it listens on, or 0 if it could not be opened
    int Hits();        // how many times the map picture has been sent
    int IconHits();    // how many times the players-left icon has been sent
    int RarityHits(int Rarity);   // 0 common to 4 legendary
    int CompassHits(); // how many times the compass tabs have been sent
    int ExtraHits();
    int ArrowHits();   // how many times the map arrow has been sent
}
