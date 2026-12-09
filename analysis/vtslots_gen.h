// 自动生成，勿手改：build_vtslots.py
// 由 RTW89Wifi.kext（macOS 27 真实 IO80211 头编译）反推的槽位表。
// 用途：按名字修复我方虚表，替代 mtkvt484 的常量位移。
#ifndef MTK_VTSLOTS_GEN_H
#define MTK_VTSLOTS_GEN_H

struct MtkVtSlotFix { unsigned short realSlot; unsigned short ourSlot; };

// realSlot = 27 真实槽号；ourSlot = 我方原始 vtable(ovt) 里同名方法的槽号
static const MtkVtSlotFix kMtkVtSlotFix[] = {
    { 477,  478},  // setMacAddress
    { 478,  479},  // getCHANNEL
    { 479,  480},  // getPOWERSAVE
    { 480,  481},  // getTXPOWER
    { 481,  482},  // getRATE
    { 482,  483},  // getOP_MODE
    { 483,  484},  // getRSSI
    { 484,  485},  // getSUPPORTED_CHANNELS
    { 485,  486},  // getGUARD_INTERVAL
    { 486,  487},  // getMCS
    { 487,  488},  // getPOWER_DEBUG_INFO
    { 488,  489},  // getHT_CAPABILITY
    { 489,  490},  // getMCS_VHT
    { 490,  491},  // getCHANNELS_INFO
    { 491,  492},  // getVHT_CAPABILITY
    { 492,  493},  // getROAM_PROFILE
    { 493,  494},  // getCHIP_COUNTER_STATS
    { 494,  495},  // getDBG_GUARD_TIME_PARAMS
    { 495,  496},  // getLEAKY_AP_STATS_MODE
    { 496,  497},  // getCOUNTRY_CHANNELS
    { 497,  498},  // getPRIVATE_MAC
    { 498,  499},  // getRANGING_ENABLE
    { 499,  500},  // getRANGING_START
    { 503,  501},  // getHW_SUPPORTED_CHANNELS
    { 504,  502},  // getBTCOEX_PROFILE
    { 505,  503},  // getBTCOEX_PROFILE_ACTIVE
    { 506,  504},  // getTRAP_INFO
    { 507,  505},  // getTHERMAL_INDEX
    { 508,  506},  // getMAX_NSS_FOR_AP
    { 509,  507},  // getBTCOEX_2G_CHAIN_DISABLE
    { 510,  508},  // getPOWER_BUDGET
    { 511,  509},  // getOFFLOAD_TCPKA_ENABLE
    { 512,  510},  // getRANGING_CAPS
    { 513,  511},  // getLQM_CONFIG
    { 514,  512},  // getTRAP_CRASHTRACER_MINI_DUMP
    { 515,  513},  // getBEACON_INFO
    { 516,  514},  // getCHIP_POWER_RANGE
    { 517,  515},  // getNSS
    { 518,  516},  // getHW_ADDR
    { 519,  517},  // getCHIP_DIAGS
    { 520,  518},  // getHP2P_CTRL
    { 521,  519},  // getBSS_BLACKLIST
    { 522,  520},  // getTXRX_CHAIN_INFO
    { 523,  521},  // getMIMO_STATUS
    { 524,  522},  // getCUR_PMK
    { 525,  523},  // getDYNSAR_DETAIL
    { 526,  524},  // getCOUNTRY_CHANNELS_INFO
    { 527,  525},  // getLQM_SUMMARY
    { 528,  526},  // getSLOW_WIFI_FEATURE_ENABLED
    { 529,  527},  // getTIMESYNC_INFO
    { 530,  529},  // getWCL_FW_HOT_CHANNELS
    { 531,  531},  // getWCL_BSS_INFO
    { 533,  533},  // getWCL_GET_TX_BLANKING_STATUS
    { 534,  534},  // getHE_COUNTERS
    { 535,  535},  // getWCL_CHANNELS_INFO
    { 536,  536},  // getRSN_XE
    { 537,  537},  // getSIB_COEX_STATUS
    { 538,  538},  // getWCL_EXTENDED_BSS_INFO
    { 539,  539},  // getWCL_LOW_LATENCY_INFO_STATS
    { 540,  540},  // getWCL_BGSCAN_CACHE_RESULT
    { 541,  541},  // getWCL_WNM_OFFLOAD
    { 542,  542},  // getWIFI_NOISE_PER_ANT
    { 543,  543},  // getFW_CLOCK_INFO
    { 544,  544},  // getTIMESYNC_STATS
    { 545,  545},  // getSYSTEM_SLEEP_CONFIG
    { 546,  546},  // getSMARTCCA_OPMODE
    { 547,  547},  // getLQM_STATISTICS
    { 548,  548},  // getHE_CAPABILITY
    { 549,  549},  // getDEVICE_ORIENTATION
    { 550,  550},  // getACCESSORY_STATE
    { 551,  551},  // getP2P_DEVICE_CAPABILITY
    { 552,  552},  // getPOWERTABLE_VERSION
    { 556,  553},  // setCIPHER_KEY
    { 557,  554},  // setCHANNEL
    { 558,  555},  // setPOWERSAVE
    { 559,  556},  // setTXPOWER
    { 560,  557},  // setRATE
    { 561,  558},  // setIBSS_MODE
    { 562,  559},  // setAP_MODE
    { 563,  560},  // setIE
    { 564,  561},  // setWOW_TEST
    { 565,  562},  // setCLEAR_PMKSA_CACHE
    { 566,  563},  // setVIRTUAL_IF_CREATE
    { 567,  564},  // setHT_CAPABILITY
    { 568,  565},  // setOFFLOAD_ARP
    { 569,  566},  // setOFFLOAD_NDP
    { 570,  567},  // setGAS_REQ
    { 571,  568},  // setVHT_CAPABILITY
    { 572,  569},  // setROAM_PROFILE
    { 573,  570},  // setDBG_GUARD_TIME_PARAMS
    { 574,  571},  // setLEAKY_AP_STATS_MODE
    { 575,  572},  // setPRIVATE_MAC
    { 576,  573},  // setRESET_CHIP
    { 577,  574},  // setCRASH
    { 578,  575},  // setRANGING_ENABLE
    { 579,  576},  // setRANGING_START
    { 580,  577},  // setRANGING_AUTHENTICATE
    { 581,  578},  // setTKO_PARAMS
    { 582,  579},  // setBTCOEX_PROFILE
    { 583,  580},  // setBTCOEX_PROFILE_ACTIVE
    { 584,  581},  // setTHERMAL_INDEX
    { 585,  582},  // setBTCOEX_2G_CHAIN_DISABLE
    { 586,  583},  // setPOWER_BUDGET
    { 587,  584},  // setOFFLOAD_TCPKA_ENABLE
    { 588,  585},  // setLQM_CONFIG
    { 589,  586},  // setDYNAMIC_RSSI_WINDOW_CONFIG
    { 590,  587},  // setUSB_HOST_NOTIFICATION
    { 591,  588},  // setHP2P_CTRL
    { 592,  589},  // setBSS_BLACKLIST
    { 593,  590},  // setSET_PROPERTY
    { 594,  591},  // setROAM_CACHE_UPDATE
    { 595,  592},  // setPM_MODE
    { 596,  594},  // setREALTIME_QOS_MSCS
    { 597,  597},  // setWCL_LEAVE_NETWORK
    { 598,  598},  // setWCL_REASSOC
    { 599,  599},  // setWCL_SET_ROAM_LOCK
    { 600,  600},  // setWCL_LEGACY_ROAM_PROFILE_CONFIG
    { 601,  601},  // setWCL_ROAM_PROFILE_CONFIG
    { 602,  602},  // setWCL_ROAM_USER_CACHE
    { 603,  603},  // setWCL_SCAN_ABORT
    { 604,  604},  // setWCL_REAL_TIME_MODE
    { 605,  605},  // setWCL_ARP_MODE
    { 606,  606},  // setWCL_JOIN_ABORT
    { 607,  607},  // setWCL_TRIGGER_CC
    { 608,  608},  // setWCL_SCAN_REQ
    { 609,  609},  // setWCL_ASSOCIATE
    { 610,  610},  // setWCL_QOS_PARAMS
    { 611,  611},  // setWCL_LINK_UP_DONE
    { 612,  612},  // setWCL_SET_SCAN_HOME_AWAY_TIME
    { 613,  613},  // setVOICE_IND_STATE
    { 614,  614},  // setRSN_XE
    { 615,  615},  // setMWS_ACCESSORY_POWER_LIMIT_WIFI_ENH
    { 616,  616},  // setWCL_ULOFDMA_STATE
    { 617,  617},  // setWCL_ACTION_FRAME
    { 618,  618},  // setGAS_ABORT
    { 619,  619},  // setOS_FEATURE_FLAGS
    { 620,  620},  // setDHCP_RENEWAL_DATA
};

// 我方没有同名方法，必须用安全 stub 兜底（返回 unsupported，不碰缓冲）
static const unsigned short kMtkVtStubSlots[] = {
    17, 500, 501, 502, 532, 553, 554, 555, 621, 622, 623, 624, 625, 626, 627, 628, 629, 630, 631, 632, 633, 634, 635, 636, 637, 638, 639, 640, 641, 642, 643, 644, 645, 646, 647, 648, 649, 650, 651, 652, 653, 654, 655, 656, 657, 658, 659, 660, 661, 662, 663, 664, 665, 666, 667, 668, 669, 670, 671, 672, 673, 674, 675, 676, 677
};

#endif
