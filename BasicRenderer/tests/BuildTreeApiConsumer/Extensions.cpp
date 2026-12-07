#include <BasicRenderer/Extensions/SettingAccess.h>

int main() {
    auto type = br::extensions::GetSettingValueType("enableShadows");
    (void)type;
    return 0;
}
