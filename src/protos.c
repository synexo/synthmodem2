/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 * The protocol registry (Handshake.js PROTOCOLS).
 */
#include "smcore.h"

sm_proto *sm_proto_new(sm_protocol id, sm_role role, const sm_config *cfg)
{
    switch (id) {
    case SM_V21: return sm_v21_new(role, cfg);
    case SM_BELL103: return sm_bell103_new(role, cfg);
    case SM_V22: return sm_v22_new(role, cfg);
    case SM_V22BIS: return sm_v22bis_new(role, cfg);
    case SM_V23: return sm_v23_new(role, cfg);
    case SM_V29: return sm_v29_new(role, cfg);
#if SM_HIGH_SPEED
    case SM_V32: return sm_v32_new(role, cfg);
    case SM_V32BIS: return sm_v32bis_new(role, cfg);
    case SM_V34: return sm_v34_new(role, cfg);
    case SM_V90: return sm_v90_new(role, cfg);
#endif
    default: return 0;
    }
}

int sm_protocol_available(sm_protocol p)
{
    if (p < 0 || p >= SM_NPROTO) return 0;
    return SM_HIGH_SPEED || (p != SM_V32 && p != SM_V32BIS && p != SM_V34 && p != SM_V90);
}
