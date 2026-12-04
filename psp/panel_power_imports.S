.set noreorder
#include "pspimport.s"
IMPORT_START "sceSyscon_driver",0x00090000
IMPORT_FUNC "sceSyscon_driver",0x19D5A97A,sceSysconCtrlCharge
IMPORT_FUNC "sceSyscon_driver",0x18BFBE65,sceSysconCtrlLED
IMPORT_FUNC "sceSyscon_driver",0xFC32141A,sceSysconGetPowerSupplyStatus
