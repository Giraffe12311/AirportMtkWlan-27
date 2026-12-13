// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
// Modified by the RZ616/Tahoe derivative on 2026-10-22; see MODIFICATIONS.md.
//
//  AirportItlwmSkywalkInterface.hpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#ifndef AirportItlwmSkywalkInterface_hpp
#define AirportItlwmSkywalkInterface_hpp

#ifdef AIRPORT_WCL
#include "WCL/WCL.hpp"
#endif

#include <Airport/Apple80211.h>

#ifdef AIRPORT_WCL
#define AIRPORT_SKYWALK_OVERRIDE
#else
#define AIRPORT_SKYWALK_OVERRIDE override
#endif

struct ieee80211com;

/*
 * 0.5.28：全量虚函数命中探针。
 *
 * 扫描请求在 27 上既没走 legacy setSCAN_REQ，也没走 WCL case 0，
 * isCommandProhibited 的位图里也没有 SCAN_REQ(10)。与其继续猜，
 * 把所有「返回 kIOReturnUnsupported」的覆写都打上记号：命中就记
 * 自己的行号（__LINE__），最后从 ioreg 的 SimpleMtkWlanSv 读回来，
 * 再按行号回查函数名。这样一次重启就能看到 27 到底调了哪几格。
 */
extern "C" {
extern unsigned long mtk_sv_bits[16];
extern unsigned long mtk_sv_last[12];
extern unsigned long mtk_sv_n;
/* 0.5.34：两个"高层配置"入口的负载抓取（见 MtkLog.cpp） */
extern void mtk_setprop_hit(const void *p);
extern void mtk_feat_hit(const void *p);
}

#define MTKSV(tag) do {                                              \
    unsigned _svt = (unsigned)(tag);                                 \
    mtk_sv_bits[(_svt >> 6) & 15] |= (1UL << (_svt & 63));           \
    mtk_sv_last[11] = mtk_sv_last[10]; mtk_sv_last[10] = mtk_sv_last[9]; \
    mtk_sv_last[9] = mtk_sv_last[8];  mtk_sv_last[8] = mtk_sv_last[7];   \
    mtk_sv_last[7] = mtk_sv_last[6];  mtk_sv_last[6] = mtk_sv_last[5];   \
    mtk_sv_last[5] = mtk_sv_last[4];  mtk_sv_last[4] = mtk_sv_last[3];   \
    mtk_sv_last[3] = mtk_sv_last[2];  mtk_sv_last[2] = mtk_sv_last[1];   \
    mtk_sv_last[1] = mtk_sv_last[0];  mtk_sv_last[0] = _svt;             \
    ++mtk_sv_n;                                                      \
} while (0)

/*
 * 0.4.64：把关联后的信道 / 带宽 / 标称速率写到接口属性上。
 * IO80211Family 自己填的 IO80211ChannelBandwidth 是扫描阶段的旧值（20MHz），
 * 关联后需要重写。实现见 AirportItlwmSkywalkInterface.cpp。
 */
void mwx_publish_link_props(IOService *iface, struct ieee80211com *ic, int nss);

/*
 * 0.4.68 AWDL 探针：boot-arg smtw_awdl（默认 1 启用，置 0 回到 Unsupported 行为）、
 * smtw_awdl_cap（能力位掩码，默认 0x08 = capabilities[6] 的假设 AWDL 位）。
 * 返回 true 表示探针生效；*capMask 填能力位掩码。实现见 WCL/WCL.cpp。
 */
bool mwx_awdl_probe(uint32_t *capMask);

class AirportItlwmSkywalkInterface : public IO80211InfraProtocol {
    OSDeclareDefaultStructors(AirportItlwmSkywalkInterface)

public:
    /*
     * 0.4.69 AWDL 探针：轻量初始化（不走 initWCL/scanSource），
     * 供主接口 attach 成功后创建第二个角色为 AWDL 的接口实例。
     * 角色与 BSD 命名由调用方 setInterfaceRole(APPLE80211_VIF_AWDL) 完成。
     */
    /* 0.6.57：防止 IOSkywalkNetworkBSDClient::start+0x31d 的空指针 panic */
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    bool initAwdlProbe(IOService *provider);

    /*
     * 0.5.09：从虚函数里截属性查询。
     *
     * 27 的命令 254 在进到我们的实现之前，会先 getProperty(iface, <key>)，
     * 拿不到就直接返回 0xe082280e（thunk254 @ 0x1f68c62）。
     * 那个 key 是运行时构造的 OSSymbol，静态地址里根本不是字符串
     * （0.5.08 读出来是 0xC9 / '#'），猜名字这条路走不通。
     *
     * 但 getProperty 是 IORegistryEntry 的虚函数，而 iface 就是我们这个对象，
     * 所以在这里重写就能把 key 的名字原样截下来，不需要任何地址推算。
     *
     * 行为：先照原样返回给上层的值；只有结果为 NULL（真正"缺属性"）时才记账。
     * 同一个 key 被问满 3 次才返回 true 放行 —— 只问一次的多半是可选查询，
     * 不去干扰它。boot-arg mtkstrictprop=1 只记录、绝不放行。
     */
    OSObject * getProperty(const OSSymbol *aKey) const override;
    OSObject * getProperty(const OSString *aKey) const override;
    OSObject * getProperty(const char *aKey) const override;
#ifdef AIRPORT_WCL
    IOReturn getBSS_BLACKLIST(bss_blacklist*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getHE_COUNTERS(apple80211_he_counters_ctl*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getWCL_WNM_OFFLOAD(apple80211_wcl_wnm_offload_t*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getFW_CLOCK_INFO(apple80211_fw_clock_info*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getTIMESYNC_STATS(apple80211_timesync_stats*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getSYSTEM_SLEEP_CONFIG(apple80211_system_sleep_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
#if __IO80211_TARGET != __MAC_15_2
    IOReturn getSMARTCCA_OPMODE(apple80211_smartcca_opmode*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getLQM_STATISTICS(apple80211_lqm_statistics*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getDEVICE_ORIENTATION(apple80211_device_orientation*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getACCESSORY_STATE(apple80211_device_accessory_info*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getP2P_DEVICE_CAPABILITY(apple80211_p2p_device_capability*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn getPOWERTABLE_VERSION(apple80211_powertable_version_data*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    IOReturn setCLEAR_PMKSA_CACHE(void*) override;
    IOReturn setDYNAMIC_RSSI_WINDOW_CONFIG(apple80211_dynamic_rssi_window_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setBSS_BLACKLIST(bss_blacklist*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_LEGACY_ROAM_PROFILE_CONFIG(apple80211_legacy_roam_profile_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_ARP_MODE(apple80211_wcl_arp_mode*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_QOS_PARAMS(apple80211_wcl_qos_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setVOICE_IND_STATE(apple80211_voice_ind_state*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_ACCESSORY_POWER_LIMIT_WIFI_ENH(apple80211_mws_accessory_power_limit*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setPOWER_PROFILE(apple80211_power_profile*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setHEARTBEAT(void*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setINTERFACE_SETTING(apple80211_interface_setting*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setBYPASS_TX_POWER_CAP(apple80211_bypass_tx_power_cap*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setFACETIME_WIFICALLING_PARAMS(apple80211_facetime_wificalling_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setIPV4_PARAMS(apple80211_ipv4_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_WNM_OPS(apple80211_wcl_wnm_config_t*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_WNM_OFFLOAD(apple80211_wcl_wnm_offload_t*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_LIMITED_AGGREGATION(apple80211_limited_aggregation_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_BCN_MUTE_CONFIG(apple80211_bcn_mute_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setEAP_FILTER_CONFIG(apple80211_eap_filter_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWOW_LOW_POWER_MODE(apple80211_wow_low_power_mode*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setDUAL_POWER_MODE(apple80211_dual_power_mode_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_UPDATE_FAST_LANE(apple80211_fastlane*) override;
    IOReturn setWCL_ASSOCIATED_SLEEP(apple80211_associated_sleep_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setCONGESTION_CTRL_IND(apple80211_congestion_control_indication*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setSTAND_ALONE_MODE_STATE(apple80211_standalone_state*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setIPV6_PARAMS(apple80211_ipv6_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setINFRA_ENUMERATED(apple80211_infra_enumerated*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setLMTPC_CONFIG(apple80211_lmtpc_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTRAFFIC_ENG_PARAMS(apple80211_traffic_eng_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setLE_SCAN_PARAM(apple80211_le_scan_params*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTIMESYNC_GPIO(apple80211_timesync_gpio*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setHOST_CLOCK_INFO(apple80211_host_clock_info*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setFW_CLOCK_SOURCE(apple80211_fw_clock_source*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTIMESYNC_TX_POLICY(apple80211_timesync_tx_policy*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTIMESYNC_RX_POLICY(apple80211_timesync_rx_policy*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTIMESTAMPING_EN(apple80211_timestamping_en*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWCL_SOI_CONFIG(appl80211_sleep_on_inactivity_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_TIME_SHARING_WIFI_ENH(apple80211_mws_time_sharing*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_WIFI_TYPE_7_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_COEX_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_DISABLE_OCL_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_RFEM_CONFIG_WIFI_ENH(apple80211_mws_rfem_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_ASSOC_PROTECTION_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_SCAN_FREQ_WIFI_ENH(apple80211_mws_scan_freq*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_SCAN_FREQ_MODE_WIFI_ENH(apple80211_mws_scan_freq_mode*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_CONDITION_ID_BITMAP_WIFI_ENH(apple80211_mws_condition_id_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMWS_ANTENNA_SELECTION_WIFI_ENH(apple80211_mws_antenna_selection*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setNDD_REQ(apple80211_ndd_data*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setDBRG_ENTROPY(apple80211_drbg_entropy*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setSDB_ENABLE(apple80211_sdb_enable*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
#if __IO80211_TARGET != __MAC_15_2
    IOReturn setBTCOEX_EXT_PROFILE(apple80211_btcoex_ext_profile*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setDEVICE_ORIENTATION(apple80211_device_orientation*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setACCESSORY_STATE(apple80211_device_accessory_info*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setOS_ELIGIBILITY(apple80211_os_eligibility*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setTX_MODE_CONFIG(apple80211_tx_mode_config*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMITIGATE_INTERFERENCE(apple80211_mitigate_interference*) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setMacAddress(mloAddrArray &) override;
#endif
    IOReturn getROAM_PROFILE(apple80211_roam_profile_all_bands *) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setROAM_PROFILE(apple80211_roam_profile_all_bands *) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
#if __IO80211_TARGET != __MAC_15_2
    IOReturn setWCL_JOIN_ABORT(apple80211_wcl_abort_join *) override;
#endif
    IOReturn setWCL_ASSOCIATE(apple80211AssocCandidates *) override;
#if __IO80211_TARGET == __MAC_15_2
    IOReturn setMacAddress(ether_addr &) override;
    IOReturn getWIFI_BT_5G_POLICY(apple80211_wifi_bt_5g_policy_t *) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
    IOReturn setWIFI_BT_5G_POLICY(apple80211_wifi_bt_5g_policy_t *) override { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
#endif

    virtual bool init(IOService *) AIRPORT_SKYWALK_OVERRIDE;

    /*
     * 0.5.22：27 的 ioctl 总闸门（vt+0xcf8 = 槽 415）。
     *
     * 27 的每个 apple80211 handler 都是这个形状：
     *     routeIoctlToWcl(...)            -> 没有 WCL agent 时返回 0xE082280F
     *     if (isCommandProhibited(this, cmd)) return <该返回值>;
     *     if (!safeMetaCast(this, IO80211InfraProtocol)) return 0xE082280E;
     *     [vt+0xf20](this, buf)           -> 真正的 handler
     * 基类实现对第三方驱动返回 6（真值），于是 OP_MODE / SUPPORTED_CHANNELS
     * 在到达我们之前就被判“禁止”。airportd 拿不到信道表，扫描请求
     * 0.00s 空转、缓存永远为空。我们既然是接口的最终实现者，就不该拦任何命令。
     */
    virtual bool isCommandProhibited(int) AIRPORT_SKYWALK_OVERRIDE;

    /*
     * 0.5.00：以下六个原本完全没实现，落到基类空桩上。
     * 后果是 airportd 问 "power" 时拿到 kIOReturnUnsupported(err=45)，
     * Wi-Fi 在系统设置里永远显示 "关闭"，一扫就报错。
     * WCL 的用法是自己维护一份 power/enabled 状态，把这三个回调打进来。
     */
    virtual void powerOnNotification(void) AIRPORT_SKYWALK_OVERRIDE;
    virtual void powerOffNotification(void) AIRPORT_SKYWALK_OVERRIDE;
    virtual bool isInterfaceEnabled(void) AIRPORT_SKYWALK_OVERRIDE;
    virtual ether_addr *getSelfMacAddr(void) AIRPORT_SKYWALK_OVERRIDE;
    virtual void enableDatapath(void) AIRPORT_SKYWALK_OVERRIDE;
    virtual void disableDatapath(void) AIRPORT_SKYWALK_OVERRIDE;

    /*
     * 0.5.48：接口层 MAC 一律钉死为硬件地址。
     *
     * 0.5.17 起控制器层的 setHardwareAddress / setPRIVATE_MAC 都已经拒绝
     * 随机地址，但 en1 实测仍然是 xx:xx:xx:xx:xx:xx（本地管理位为 1 的
     * 随机地址），硬件是 xx:xx:xx:xx:xx:xx —— 说明 27 不是在控制器层改的，
     * 而是 attach 之后直接调接口层的 setHardwareAddress 改 ifnet 的 lladdr。
     * 这一层原来落到 IO80211SkywalkInterface 的默认实现，我们没拦。
     *
     * 现在两个入口都覆盖：请求地址和硬件不一致时仍然把硬件地址交给基类，
     * 保证 BSD 接口、扫描、关联、EAPOL 用的都是同一个真实 MAC。
     * 计数发布在 SimpleMtkWlanMac 上，重启后能确认 27 到底问过几次。
     */
    virtual IOReturn setHardwareAddress(ether_addr *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getHardwareAddress(ether_addr *) AIRPORT_SKYWALK_OVERRIDE;

    /*
     * 0.5.54：把硬件地址提交给 IO80211 的 MacAddressAgent。
     * 详见 .cpp 里的说明 —— agent 里存 0 会让关联请求在苹果那层就被判非法。
     */
    void seedMacAddressAgent(const char *tag);

//    virtual ifnet_t getBSDInterface(void) AIRPORT_SKYWALK_OVERRIDE;
    
    void associateSSID(uint8_t *ssid, uint32_t ssid_len, const struct ether_addr &bssid, uint32_t authtype_lower, uint32_t authtype_upper, uint8_t *key, uint32_t key_len, int key_index);
    void setPTK(const u_int8_t *key, size_t key_len);
    void setGTK(const u_int8_t *key, size_t key_len, u_int8_t kid, u_int8_t *rsc);
    
public:
    virtual IOReturn getSSID(apple80211_ssid_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getAUTH_TYPE(apple80211_authtype_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getCHANNEL(apple80211_channel_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getPOWERSAVE(apple80211_powersave_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getTXPOWER(apple80211_txpower_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getRATE(apple80211_rate_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getBSSID(apple80211_bssid_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getSCAN_RESULT(apple80211_scan_result *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getSTATE(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getPHY_MODE(apple80211_phymode_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getOP_MODE(apple80211_opmode_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getRSSI(apple80211_rssi_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getNOISE(apple80211_noise_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getSUPPORTED_CHANNELS(apple80211_sup_channel_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getLOCALE(apple80211_locale_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getDEAUTH(apple80211_deauth_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getRATE_SET(apple80211_rate_set_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getDTIM_INT(apple80211_dtim_int_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSTATION_LIST(apple80211_sta_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRSN_IE(apple80211_rsn_ie_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getAP_IE_LIST(apple80211_ap_ie_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getSTATS(apple80211_stats_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getASSOCIATION_STATUS(apple80211_assoc_status_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getGUARD_INTERVAL(apple80211_guard_interval_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getMCS(apple80211_mcs_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getMCS_INDEX_SET(apple80211_mcs_index_set_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getWOW_PARAMETERS(apple80211_wow_parameter_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getWOW_ENABLED(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getPID_LOCK(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSTA_IE_LIST(apple80211_sta_ie_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSTA_STATS(apple80211_sta_stats_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBT_COEX_FLAGS(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCURRENT_NETWORK(apple80211_scan_result *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getRSSI_BOUNDS(apple80211_rssi_bounds_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getPOWER_DEBUG_INFO(apple80211_power_debug_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getHT_CAPABILITY(apple80211_ht_capability *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getLINK_CHANGED_EVENT_DATA(apple80211_link_changed_event_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getEXTENDED_STATS(apple80211_extended_stats *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBEACON_PERIOD(apple80211_beacon_period_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getVHT_MCS_INDEX_SET(apple80211_vht_mcs_index_set_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getMCS_VHT(apple80211_mcs_vht_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getGAS_RESULTS(apple80211_gas_result_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn getCHANNELS_INFO(apple80211_channels_info *) override;
#else
    virtual IOReturn getCHANNELS_INFO(apple80211_channels_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getVHT_CAPABILITY(apple80211_vht_capability *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBGSCAN_CACHE_RESULTS(apple80211_bgscan_cached_network_data_list *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getROAM_PROFILE(apple80211_roam_profile_band_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCHIP_COUNTER_STATS(apple80211_chip_stats *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getDBG_GUARD_TIME_PARAMS(apple80211_dbg_guard_time_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getLEAKY_AP_STATS_MODE(apple80211_leaky_ap_setting *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCOUNTRY_CHANNELS(apple80211_country_channel_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getPRIVATE_MAC(apple80211_private_mac_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRANGING_ENABLE(apple80211_ranging_enable_request_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRANGING_START(apple80211_ranging_start_request_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getAWDL_RSDB_CAPS(apple80211_rsdb_capability *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getTKO_PARAMS(apple80211_tko_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTKO_DUMP(apple80211_tko_dump *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    virtual IOReturn getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data *data) AIRPORT_SKYWALK_OVERRIDE { return getSUPPORTED_CHANNELS(data); }
#else
    virtual IOReturn getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data *data) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getBTCOEX_PROFILE(apple80211_btcoex_profile *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBTCOEX_PROFILE_ACTIVE(apple80211_btcoex_profile_active_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTRAP_INFO(apple80211_trap_info_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTHERMAL_INDEX(apple80211_thermal_index_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getMAX_NSS_FOR_AP(apple80211_btcoex_max_nss_for_ap_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBTCOEX_2G_CHAIN_DISABLE(apple80211_btcoex_2g_chain_disable *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getPOWER_BUDGET(apple80211_power_budget_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getOFFLOAD_TCPKA_ENABLE(apple80211_offload_tcpka_enable_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRANGING_CAPS(apple80211_ranging_capabilities_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSUPPRESS_SCANS(apple80211_suppress_scans_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getHOST_AP_MODE_HIDDEN(apple80211_host_ap_mode_hidden_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getLQM_CONFIG(apple80211_lqm_config_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTRAP_CRASHTRACER_MINI_DUMP(apple80211_trap_mini_dump_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getHE_CAPABILITY(apple80211_he_capability *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn getBEACON_INFO(apple80211_beacon_info_t *) override;
#else
    virtual IOReturn getBEACON_INFO(apple80211_beacon_info_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getSOFTAP_PARAMS(apple80211_softap_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCHIP_POWER_RANGE(apple80211_chip_power_limit *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSOFTAP_STATS(apple80211_softap_stats *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getNSS(apple80211_nss_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getHW_ADDR(apple80211_hw_mac_address *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getHE_MCS_INDEX_SET(apple80211_he_mcs_index_set_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCHIP_DIAGS(appl80211_chip_diags_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getHP2P_CTRL(apple80211_hp2p_ctrl *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getREQUEST_BSS_BLACKLIST(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getASSOC_READY_STATUS(apple80211_assoc_ready *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTXRX_CHAIN_INFO(apple80211_txrx_chain_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getMIMO_STATUS(apple80211_mimo_status *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCUR_PMK(apple80211_pmk *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getDYNSAR_DETAIL(apple80211_dynsar_detail *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRANDOMISATION_STATUS(apple80211_mac_randomisation_status *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn getCOUNTRY_CHANNELS_INFO(apple80211_channels_info *) override;
#else
    virtual IOReturn getCOUNTRY_CHANNELS_INFO(apple80211_channels_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getLQM_SUMMARY(apple80211_lqm_summary *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCOLOCATED_NETWORK_SCOPE_ID(apple80211_colocated_network_scope_id *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn getBEACON_SCAN_CACHE_REQ(apple80211_scan_result *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSLOW_WIFI_FEATURE_ENABLED(apple80211_slow_wifi_feature_enabled *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCCA(apple80211_interface_cca_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRX_RATE(apple80211_rate_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getTIMESYNC_INFO(apple80211_timesync_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSENSING_DATA(apple80211_sensing_data_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getCOUNTRY_BAND_SUPPORT(apple80211_country_band_support *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getWCL_FW_HOT_CHANNELS(apple80211_fw_hot_channels *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    virtual IOReturn getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *) override;
#else
    virtual IOReturn getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
#ifdef AIRPORT_WCL
    virtual IOReturn getWCL_BSS_INFO(apple80211_beacon_msg *) override;
#else
    virtual IOReturn getWCL_BSS_INFO(apple80211_beacon_msg *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
#ifdef AIRPORT_WCL
    IOReturn getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *) override;
#else
    virtual IOReturn getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getWCL_GET_TX_BLANKING_STATUS(uint *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSSID_TRANSITION_SUPPORT(apple80211_ssid_transition_feature_enabled *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn getWCL_VALID_CHANNEL_COUNT(unsigned long *);
#else
    virtual IOReturn getWCL_VALID_CHANNEL_COUNT(unsigned long *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getWCL_P2P_STATUS_FOR_SCAN(p2pStatusForScan *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn getWCL_CHANNELS_INFO(apple80211ChannelInfo *) override;
#else
    virtual IOReturn getWCL_CHANNELS_INFO(apple80211ChannelInfo *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getP2P_STEERING_METRIC(apple80211_p2p_steering_metrics *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getRSN_XE(apple80211_rsn_xe_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getSIB_COEX_STATUS(apple80211_sib_coex_status *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    virtual IOReturn getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *) override;
    IOReturn copyWCLExtendedBss(void *);
    IOReturn copyWCLChannels(void *);
    IOReturn copyWCLTrafficCounters(void *);
#else
    virtual IOReturn getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn getWCL_LOW_LATENCY_INFO_STATS(apple80211_wcl_low_latency_stats *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getWCL_BGSCAN_CACHE_RESULT(apple80211_bgscan_cached_network_data_list *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getWIFI_NOISE_PER_ANT(apple80211_noise_per_ant_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn getBLOCKED_BANDS(apple80211_blocked_bands *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSSID(apple80211_ssid_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setAUTH_TYPE(apple80211_authtype_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setCIPHER_KEY(apple80211_key *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setCHANNEL(apple80211_channel_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setPOWERSAVE(apple80211_powersave_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setTXPOWER(apple80211_txpower_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRATE(apple80211_rate_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSCAN_REQ(apple80211_scan_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setASSOCIATE(apple80211_assoc_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setDISASSOCIATE(apple80211_disassoc_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setIBSS_MODE(apple80211_network_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setHOST_AP_MODE(apple80211_network_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setAP_MODE(apple80211_apmode_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setDEAUTH(apple80211_deauth_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setTX_ANTENNA(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setANTENNA_DIVERSITY(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRSN_IE(apple80211_rsn_ie_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setBACKGROUND_SCAN(apple80211_bgscan_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWOW_PARAMETERS(apple80211_wow_parameter_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWOW_ENABLED(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setPID_LOCK(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSTA_AUTHORIZE(apple80211_sta_authorize_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSTA_DISASSOCIATE(apple80211_sta_disassoc_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSTA_DEAUTH(apple80211_sta_disassoc_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRSN_CONF(apple80211_rsn_conf_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setIE(apple80211_ie_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWOW_TEST(apple80211_wow_test_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSCANCACHE_CLEAR(void *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setVIRTUAL_IF_CREATE(apple80211_virt_if_create_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setBT_COEX_FLAGS(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setROAM(apple80211_sta_roam_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setHT_CAPABILITY(apple80211_ht_capability *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setAWDL_FORCED_ROAM_CONFIG(apple80211_awdl_forced_roam_config *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setOFFLOAD_ARP(apple80211_offload_arp_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setOFFLOAD_NDP(apple80211_offload_ndp_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setOFFLOAD_SCAN(apple80211_offload_scan_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setGAS_REQ(apple80211_gas_query_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setGAS_START(apple80211_gas_query_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setGAS_SET_PEER(apple80211_gas_peer_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setVHT_CAPABILITY(apple80211_vht_capability *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setROAM_PROFILE(apple80211_roam_profile_band_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setAWDL_ENABLE_ROAMING(void *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setDBG_GUARD_TIME_PARAMS(apple80211_dbg_guard_time_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setLEAKY_AP_STATS_MODE(apple80211_leaky_ap_setting *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    /*
     * 0.5.17：明确「不支持随机/私有 MAC」。
     *
     * 0.4.67 那版是收下请求、回 Success，但不改 MAC：界面里仍显示
     * “轮换/固定”，airportd 以为生效了，于是在每次扫描后反复重放请求，
     * 而驱动每次都假装成功 —— 状态长期不一致。
     *
     * 用户明确要求不要这个功能，所以改成回 kIOReturnUnsupported：
     * 27 收到 unsupported 就不再重试，界面按“不支持”处理，
     * 网卡始终使用自己的硬件 MAC（固件也不会为此重启，MT7922 上
     * 那次 MAC_ENABLE 超时就是被“改 MAC 要重启 HAL”拖死的）。
     */
    virtual IOReturn setPRIVATE_MAC(apple80211_private_mac_data *) AIRPORT_SKYWALK_OVERRIDE;
    virtual IOReturn setRESET_CHIP(apple80211_reset_command *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setCRASH(apple80211_crash_command *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRANGING_ENABLE(apple80211_ranging_enable_request_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRANGING_START(apple80211_ranging_start_request_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRANGING_AUTHENTICATE(apple80211_ranging_authenticate_request_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setTKO_PARAMS(apple80211_tko_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setBTCOEX_PROFILE(apple80211_btcoex_profile *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setBTCOEX_PROFILE_ACTIVE(apple80211_btcoex_profile_active_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setTHERMAL_INDEX(apple80211_thermal_index_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setBTCOEX_2G_CHAIN_DISABLE(apple80211_btcoex_2g_chain_disable *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setPOWER_BUDGET(apple80211_power_budget_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setOFFLOAD_TCPKA_ENABLE(apple80211_offload_tcpka_enable_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSUPPRESS_SCANS(apple80211_suppress_scans_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setHOST_AP_MODE_HIDDEN(apple80211_host_ap_mode_hidden_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setLQM_CONFIG(apple80211_lqm_config_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSOFTAP_PARAMS(apple80211_softap_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSOFTAP_TRIGGER_CSA(apple80211_softap_csa_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSOFTAP_WIFI_NETWORK_INFO_IE(apple80211_softap_wifi_network_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setBTCOEX_DISABLE_ULOFDMA(uint *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSCAN_CONTROL(apple80211_scan_control_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setUSB_HOST_NOTIFICATION(apple80211_usb_host_notification_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSET_MAC_ADDRESS(apple80211_set_mac_address *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setHP2P_CTRL(apple80211_hp2p_ctrl *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setABORT_SCAN(apple80211_abort_scan *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSET_PROPERTY(apple80211_set_property_unserialized_data *d) AIRPORT_SKYWALK_OVERRIDE { mtk_setprop_hit(d); return kIOReturnSuccess; }
    virtual IOReturn setROAM_CACHE_UPDATE(apple80211_roam_cache_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(591); }
    virtual IOReturn setPM_MODE(apple80211_pm_mode *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(592); }
    virtual IOReturn setSET_WIFI_ASSERTION_STATE(apple80211_wifi_assertion_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(593); }
    virtual IOReturn setREASSOCIATE_WITH_CORECAPTURE(apple80211_capture_debug_info_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setLINKDOWN_DEBOUNCE_STATUS(apple80211_linkdown_debounce_status *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setSOFTAP_EXTENDED_CAPABILITIES_IE(apple80211_softap_extended_capabilities_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setREALTIME_QOS_MSCS(apple80211_state_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(594); }
    virtual IOReturn setSENSING_ENABLE(apple80211_sensing_enable_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(595); }
    virtual IOReturn setSENSING_DISABLE(apple80211_sensing_disable_t *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptLeave(596); }
    virtual IOReturn setNANPHS_ASSOCIATION(apple80211_nan_link_association_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setNANPHS_TERMINATED(apple80211_nan_link_association_info *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn set6G_MODE(apple80211_6G_mode *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn setWCL_LEAVE_NETWORK(apple80211_leave_network *) override;
#else
    virtual IOReturn setWCL_LEAVE_NETWORK(apple80211_leave_network *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setWCL_REASSOC(apple80211_reassoc *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptLeave(598); }
    virtual IOReturn setWCL_SET_ROAM_LOCK(apple80211_set_roam_lock *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(599); }
    virtual IOReturn setWCL_ROAM_PROFILE_CONFIG(apple80211_roam_profile_config *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(601); }
    virtual IOReturn setWCL_ROAM_PROFILE_CONFIGV1(apple80211_roam_profile_configV1 *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(600); }
    virtual IOReturn setWCL_ROAM_USER_CACHE(apple80211_user_roam_cache *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(602); }
    virtual IOReturn setWCL_SET_MULTI_AP_ENV(apple80211_set_multi_ap_env *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn setWCL_SCAN_ABORT(void *) override;
#else
    virtual IOReturn setWCL_SCAN_ABORT(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setWCL_REAL_TIME_MODE(apple80211_wcl_real_time_mode *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(604); }
    virtual IOReturn setWCL_GARP_MODE(apple80211_wcl_garp_mode *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptNoop(605); }
#if defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_15_2
    IOReturn setWCL_JOIN_ABORT(void *) override;
#else
    virtual IOReturn setWCL_JOIN_ABORT(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptAbort(606); }
#endif
    virtual IOReturn setWCL_TRIGGER_CC(triggerCC *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return mtkWclOptAbort(607); }
#ifdef AIRPORT_WCL
    IOReturn setWCL_SCAN_REQ(apple80211ScanRequest *) override;
#else
    virtual IOReturn setWCL_SCAN_REQ(apple80211ScanRequest *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setWCL_ASSOCIATE(apple80211_assoc_candidates *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_PROTECT_IP(apple80211_wcl_protect_ip_mode *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_LINK_UP_DONE(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    IOReturn setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *) override;
#else
    virtual IOReturn setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setWCL_VOLUNTARY_NETWORK_DISCONNECT(apple80211_wcl_voluntary_network_disconnect *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    virtual IOReturn setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *) override;
#else
    virtual IOReturn setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setSLOW_WIFI_RECOVERY(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setRSN_XE(apple80211_rsn_xe_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_ULOFDMA_STATE(apple80211_wcl_ulofdma_state *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_ACTION_FRAME(apple80211_wcl_action_frame *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_REAL_TIME_POLICY(apple80211_wcl_real_time_policy *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setGAS_ABORT(void *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setOS_FEATURE_FLAGS(apple80211_feature_flags *f) AIRPORT_SKYWALK_OVERRIDE { mtk_feat_hit(f); return kIOReturnSuccess; }
    virtual IOReturn setDHCP_RENEWAL_DATA(apple80211_dhcp_renewal_data *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setMOVING_NETWORK(apple80211_network_flags *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setBATTERY_POWERSAVE_CONFIG(apple80211_battery_ps_config *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setMIMO_CONFIG(apple80211_mimo_config *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_CONFIG_BG_MOTIONPROFILE(apple80211_bg_motion_profile *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_CONFIG_BG_NETWORK(apple80211_bg_network *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#ifdef AIRPORT_WCL
    /* 0.5.31：27 会下发后台扫描配置（实测各 1~2 次）。原来一律返回
     * kIOReturnUnsupported，等于告诉 27「我答应了但做不到」，它就可能
     * 不再进入扫描流程。这里改为接受配置、只把原始字节记录下来。 */
    IOReturn setWCL_CONFIG_BGSCAN(apple80211_bg_scan *) override;
    IOReturn setWCL_CONFIG_BG_PARAMS(apple80211_bg_params *) override;
#else
    virtual IOReturn setWCL_CONFIG_BGSCAN(apple80211_bg_scan *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    virtual IOReturn setWCL_CONFIG_BG_PARAMS(apple80211_bg_params *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
#endif
    virtual IOReturn setBLOCKED_BANDS(apple80211_blocked_bands *) AIRPORT_SKYWALK_OVERRIDE { MTKSV(__LINE__); return kIOReturnUnsupported; }
    
#ifdef AIRPORT_WCL
    bool initWCL();
    void publishCountryCode();
    void free() override;
    void stopWCL();
    void pauseWCLForSleep();
    void handleWCLEvent(int, void *);
    void handleWCLLink(bool);
    void completeWCLJoinIfReady();
    /* 0.5.58：把已关联的 BSS 提前灌进 wclBssInfo。27 在 LINK_UP 当下就会
     * 取一次当前 BSS（updateBss），取到的 BSSID 为空就整条关联作废。 */
    bool seedWCLBssInfo();
    /* 0.5.60：直接回应 27 WCL 的「取当前 BSS」内部命令（0x1b1） */
    IOReturn copyRaisedBss(void *buf);
    /* 0.6.6：0x1b1 的填充体（纯内存，不取 commandGate —— 这条链本身在 gate 线程上） */
    IOReturn mtkWclBssInfoFill(void *buf);
    void completeWCLScan();
    void notifyBackgroundWCLScan();
    void reannounceWCLDriver();
    void mtkMaybeDetachWCL();   /* 0.5.23：boot-arg mtknowcl=1 时摘掉 WCL 派发对象 */
    /* 0.6.50：由 watchdog 定时走一遍 603(setWCL_SCAN_ABORT) 路径，用于免点击复现冻结 */
    void mtkFakeScanAbort();
    /*
     * 0.5.83：27 的 WCLNetManager::updateBss 只从它自己的命令通道（0x1b1）
     * 取当前 BSS，从不问驱动要（0.5.71 的运行时计数器已证死）。所以在
     * updateBss 里那个 call 上换一个目标，把关联时抓到的真实 BeaconMetadata
     * 填进它的缓冲。mtkFillBeaconMeta 只做填数据，不碰任何 Apple 结构。
     */
    void mtkPatchUpdateBss();
    bool mtkFillBeaconMeta(void *buf, size_t len);
private:
    /* 0.5.77：在 WCL 核心的命令通道表里占一格，接 0x1b1/0x1b2（取当前 BSS） */
    static IOReturn mtkChanCallback(void *ctx, uint32_t cls, void *pkt, void *arg);
    void mtkHookWCLChannel();
    void mtkUnhookWCLChannel();
    static IOReturn wclCommand(OSObject *, void *, void *, void *, void *);
    /*
     * 0.6.45：闸门安全派发。27 可能在"已持有 commandGate"的 WCL 线程上调用
     * 我们的取值虚函数（0x1b1 那条已实证）；此时再 runAction 同一把 gate
     * 就是等自己 → 无日志整机卡死。已在闸门内就直接执行 gated 体。
     */
    IOReturn mtkGateRun(IOCommandGate::Action, void *, void *);
    struct CountryUpdate;
    static void wclCountryUpdateThread(void *, void *);
    static IOReturn wclCountryUpdateGated(OSObject *, void *, void *, void *, void *);
    static IOReturn stopWCLGated(OSObject *, void *, void *, void *, void *);
    static IOReturn updateWCLLinkQualityGated(OSObject *, void *, void *, void *, void *);
    void deferWCLCountryUpdate();
    void updateWCLLinkQuality(bool = false);
    static void wclJoinTimeout(OSObject *, IOTimerEventSource *);
    IOReturn beginWCLScan(apple80211ScanRequest *);
    void clearWCLPMKSA();
    IOReturn installWCLKey(apple80211_key *);
    IOReturn accessWCLRSN(apple80211_rsn_ie_data *, bool);
    IOReturn beginWCLJoin(apple80211AssocCandidates *);
    IOReturn startWCLJoin(AirportWCL::JoinRequest &);
    void resumeWCLJoin();
    IOReturn abortWCLJoin();
    IOReturn leaveWCLNetwork();

    /*
     * 0.5.74：27 的 ioctl→虚表槽在 477..607 这一段存在 ±1 的不确定，而
     * 425(WCL_LEAVE_NETWORK) / 438(WCL_JOIN_ABORT) / 428(ROAM_LOCK) /
     * 430(ROAM_PROFILE) 恰好全挤在这一段，现在一律回 0xe00002c7，后果是：
     *   - LEAVE 收不到 → joinPending 永远为真 → 之后每个 join 都被我们以
     *     kIOReturnBusy 拒掉（实测 state 卡在 SCAN）；
     *   - JOIN_ABORT 收不到 → WCLJoinManager 只能等 10 秒 abort timeout。
     * 把相邻几槽统一成「容忍」语义：真有未收尾的 join/scan 才拆，其余一律
     * 回成功；同时按槽号记账到 SP74Opt，一轮就能反推 27 的真实落点。
     */
    IOReturn mtkWclOptNoop(unsigned slot);
    IOReturn mtkWclOptLeave(unsigned slot);
    IOReturn mtkWclOptAbort(unsigned slot);
    void finishWCLScan(IOReturn);
    /* 0.6.56：模仿 Realtek 的轻量 abort（不跑 finishWCLScan 全套） */
    void finishWCLScanAbortLight();
    void finishWCLJoin(uint16_t, uint16_t, IOReturn);
    void publishWCLBeacon(const ieee80211_node *, const uint8_t *, size_t);
    IOTimerEventSource *joinTimer;
    uint8_t joinBSSID[6];
    bool scanPending;
    bool scanCompleted;
    /*
     * 0.5.46：27 的扫描请求第一个 dword 是它自己的扫描标识。
     * ScanDone 必须把它回带，否则 27 认为这条完成事件没有对应的请求
     * （日志里被记成 source:DriverInternalScanDone），请求一直挂着：
     * 每次扫描都要等它自己的兜底（实测 21.6 秒）才算成功，
     * 攒够一定次数后 airportd 干脆不再下发扫描（sreq 冻结）。
     */
    uint32_t wclScanId;
    uint64_t lastWclScanMs;
    bool scanSkipCompletion;
    bool wclBssValid;
    bool wclLinkIndicated;
    uint8_t wclBssInfo[sizeof(AirportWCL::BeaconMetadata) + 0x800];
    uint8_t wclBeaconInfo[0x808] = {};
    uint32_t wclAssociatedBeacons = 0;
    uint32_t wclLqmBeacons = 0;
    uint32_t wclLqmReportedBeacons = 0;
    int wclReportedLinkQuality = -2;
    ifnet_t wclLinkQualityInterface = nullptr;
    bool joinPending;
    // Modified 2026-10-25: lifecycle readiness belongs to WCL as well as HAL.
    bool wclDriverReady = false;
    bool wclSleepPending = false;
    bool joinDeferred = false;
    AirportWCL::JoinRequest deferredJoin = {};
    bool assocNotified;
    bool firstBeaconNotified;
    bool portAuthorized;
    uint8_t wclPermanentMAC[6] = {};
    bool wclStopping;
    /* 0.5.00：电源/接口开关状态。airportd 靠这两个回调判断 Wi-Fi 是否可用 */
    bool sp50PowerOn = true;
    bool sp50InterfaceEnabled = true;
    // AWDL probe (0.4.68): airportd behavior observation counters, see SP40-SP44
    uint32_t sp41VifCreate = 0;
    uint32_t sp42VifRole = 0xFFFFFFFF;
    uint32_t sp44AwdlCmds = 0;
#endif

private:
    AirportItlwm *instance;
    MtkHalService *fHalService;
    
    //IO80211
    struct ieee80211_node *fNextNodeToSend;
    IOTimerEventSource *scanSource;
    bool fScanResultWrapping;
    
    u_int32_t current_authtype_lower;
    u_int32_t current_authtype_upper;
    bool disassocIsVoluntary;
};


#endif /* AirportItlwmSkywalkInterface_hpp */
