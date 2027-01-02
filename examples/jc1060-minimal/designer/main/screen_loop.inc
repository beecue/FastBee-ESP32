// Included after T05's checked GT911 bring-up and release helpers.
esp_err_t exercise(bool touch) {
    Design::Tap tap;
    uint32_t start = nowMs(), lastFrame = start, lastGood = start;
    tap.activity = start;
    Design::completed(); // beginDisplay has observed both initial frame completions.
    while (nowMs() - start < 720000) {
        vTaskDelay(pdMS_TO_TICKS(touch ? 20 : 100));
        const auto now = nowMs();
        int page = -1;
        bool wake = false;
        if (touch) {
            if (tap.idle(now, Design::sleepSeconds()) && illuminate(false) != ESP_OK) return ESP_FAIL;
            uint8_t status = 0, point[8]{};
            bool ok = readReg(statusReg, &status, 1);
            unsigned count = status & 15;
            bool ready = status & 0x80;
            if (ok && ready && count == 1) ok = readReg(statusReg+1, point, sizeof(point));
            if (ok && ready) ok = clearReady();
            if (!ok) {
                tap.cancel();
                if (now-lastGood >= 2000) return ESP_ERR_TIMEOUT;
                continue;
            }
            lastGood = now;
            if (ready) {
                bool wasAsleep = tap.asleep;
                page = tap.sample(now, count, point[0], Design::hit(le16(point+1), le16(point+3)));
                wake = wasAsleep && !tap.asleep;
            }
        }
        if (tap.asleep) continue;
        const bool dirty = Design::changed();
        if (dirty) { tap.cancel(); page = -1; }
        if (page >= 0) Design::navigate(page);
        if (page >= 0 || dirty || wake || now-lastFrame >= 1000) {
            const unsigned prior = Design::brightness();
            if (draw({}) != ESP_OK) return ESP_FAIL;
            if ((wake || Design::brightness() != prior) && illuminate(true) != ESP_OK) return ESP_FAIL;
            Design::completed();
            lastFrame = now;
        }
    }
    return ESP_OK;
}
}  // namespace

esp_err_t runTouch() {
    esp_err_t rc = openTouch();
    if (rc == ESP_OK || rc == ESP_ERR_NOT_FOUND) rc = exercise(rc == ESP_OK);
    if (!closeTouch()) return ESP_ERR_INVALID_STATE;
    return rc;
}
}  // namespace Jc
