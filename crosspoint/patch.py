#!/usr/bin/env python3
"""Правки CrossPoint Reader для двойной загрузки на Sticky.

CrossPoint живёт во втором слоте прошивки (ota_1), наш дашборд — в первом (ota_0).
- Пункт настроек «Проверить обновления» заменяется на «Вернуться к дашборду»:
  он переключает загрузку на другой слот и перезапускает устройство.
- «Обновление с SD-карты» убрано: оно перезаписало бы слот дашборда.
Запуск: python patch.py <путь к исходникам crosspoint-reader>
"""
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])

act = root / "src/activities/settings/SettingsActivity.cpp"
s = act.read_text()
s = s.replace('#include "SettingsActivity.h"\n', '#include "SettingsActivity.h"\n\n#include <esp_ota_ops.h>\n', 1)
s = s.replace(
    "    addAction(SettingsSection::General, StrId::STR_SD_FIRMWARE_UPDATE, SettingAction::SdFirmwareUpdate);\n", "")
old_case = re.search(r"      case SettingAction::CheckForUpdates:\n.*?break;\n", s, re.S)
assert old_case, "CheckForUpdates case not found"
s = s.replace(old_case.group(0), """      case SettingAction::CheckForUpdates: {
        // Sticky: вернуться к дашборду в другом слоте прошивки
        const esp_partition_t* other = esp_ota_get_next_update_partition(nullptr);
        if (other && esp_ota_set_boot_partition(other) == ESP_OK) {
          GUI.drawPopup(renderer, tr(STR_CHECK_UPDATES));
          delay(300);
          ESP.restart();
        }
        break;
      }
""")
act.write_text(s)

for lang, text in (("english", "Back to dashboard"), ("russian", "Вернуться к дашборду")):
    y = root / ("lib/I18n/translations/%s.yaml" % lang)
    t = y.read_text()
    t = re.sub(r'^STR_CHECK_UPDATES: ".*"$', 'STR_CHECK_UPDATES: "%s"' % text, t, flags=re.M)
    y.write_text(t)

print("patched")
