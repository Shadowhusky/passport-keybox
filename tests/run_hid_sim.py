#!/usr/bin/env python3
"""Compile unmodified production hid_engine.c + hid_defs.c against a host FreeRTOS/BLE mock and run ASan/UBSan."""
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "build-host" / "hid-sim"
if SIM.exists():
    shutil.rmtree(SIM)
(SIM / "freertos").mkdir(parents=True)

src = ROOT / "main" / "services" / "hid_engine.c"
copy_c = SIM / "hid_engine_prod_copy.c"
shutil.copyfile(src, copy_c)
assert copy_c.read_bytes() == src.read_bytes()

(SIM / "store.h").write_text("#pragma once\nint store_route(void);\n")
(SIM / "kb_bt.h").write_text(
    "#pragma once\n#include <stddef.h>\n#include <stdint.h>\n"
    "int kb_bt_is_connected(void);\n"
    "int kb_bt_send_input_now(int kind, const uint8_t *bytes, size_t len);\n"
)
(SIM / "esp_log.h").write_text(
    "#pragma once\n"
    "#define ESP_LOGW(...) ((void)0)\n"
    "#define ESP_LOGI(...) ((void)0)\n"
    "#define ESP_LOGE(...) ((void)0)\n"
)
(SIM / "freertos" / "FreeRTOS.h").write_text(
    "#pragma once\n#include <stdint.h>\n"
    "typedef uint32_t TickType_t;\n#define portTICK_PERIOD_MS 1\n"
    "typedef int portMUX_TYPE;\n#define portMUX_INITIALIZER_UNLOCKED 0\n"
)
(SIM / "freertos" / "task.h").write_text(
    "#pragma once\n#include \"FreeRTOS.h\"\n"
    "uint32_t xTaskGetTickCount(void);\n"
    "#define taskENTER_CRITICAL(m) do { (void)(m); } while (0)\n"
    "#define taskEXIT_CRITICAL(m) do { (void)(m); } while (0)\n"
)

cmd = [
    "clang", "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
    "-Wno-unused-variable",
    "-fsanitize=address,undefined",
    f"-I{SIM}", f"-I{ROOT / 'main' / 'services'}", f"-I{ROOT / 'main' / 'core'}",
    str(copy_c), str(ROOT / "main" / "core" / "hid_defs.c"), str(ROOT / "tests" / "hid_sim_body.c"),
    "-o", str(SIM / "hid_test"),
]
subprocess.run(cmd, check=True)
subprocess.run([str(SIM / "hid_test")], check=True)
