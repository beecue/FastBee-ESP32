#pragma once

struct SerialProvisionPayload {
    bool hello = false;
    char requestId[17] = {0};
    char ssid[33] = {0};
    char password[65] = {0};
};
