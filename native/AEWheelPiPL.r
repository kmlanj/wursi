// PiPL for an AEGP plugin (modelled on the SDK's Easy_Cheese sample). Compiled by build.cmd via PiPLtool.
#include "AEConfig.h"
#ifndef AE_OS_WIN
	#include "AE_General.r"
#endif

resource 'PiPL' (16000) {
	{
		Kind { AEGP },
		Name { "AE Wheel" },
		Category { "General Plugin" },
		Version { 65536 },
		CodeWin64X86 { "EntryPointFunc" },
	}
};
