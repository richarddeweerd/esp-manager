# 1 "/var/folders/sp/d0p_nbfs5v545sqwgc1_zcch0000gn/T/tmpz4jh_0i8"
#include <Arduino.h>
# 1 "/Users/richard/Code/esp-manager/examples/Basic/Basic.ino"


#include <EspManager.h>

EspManager esp;
void setup();
void loop();
#line 7 "/Users/richard/Code/esp-manager/examples/Basic/Basic.ino"
void setup()
{
    esp.begin();


}

void loop()
{
    esp.process();
}