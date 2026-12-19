// The partner's name and the way to them, for the overlay (coop_looks.cpp).
#pragma once
#include <string>

struct CoopTag {
    bool on = false;          // the partner is in this area and out of the view
    std::string name;
    float x = 0, y = 0;       // in the window: at the view's edge, toward them
    float dx = 0, dy = 0;     // the way there
    float alpha = 1;
    int rgb = 0;              // their suit's color
};
CoopTag coop_partner_tag(float width, float height);   // any thread
