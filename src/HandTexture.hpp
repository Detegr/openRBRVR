#pragma once

#include <d3d9.h>
#include <string>

IDirect3DTexture9* load_hand_texture(IDirect3DDevice9* dev, const std::string& tex);
