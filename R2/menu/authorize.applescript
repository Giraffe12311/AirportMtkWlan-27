on run args
    set baseDir to quoted form of (item 1 of args)
    set operation to item 2 of args
    set reconnect to operation is "online-reconnect" or operation is "browse-reconnect"
    if operation is "online-reconnect" then set operation to "online"
    if operation is "browse-reconnect" then set operation to "browse"
    set networkName to quoted form of (item 3 of args)
    set ownerID to (item 4 of args) as integer
    set prefix to "cd " & baseDir & " || exit 1; umask 077; export PATH=/usr/bin:/bin:/usr/sbin:/sbin; "
    if operation is "browse" or operation is "browse-scoped" then
        set commandLine to quoted form of operation & " " & networkName & " " & (ownerID as text)
        if operation is "browse" then
            set messageText to "扫描后 90 秒内可选择一个开放网络。选择后会切换系统默认 IPv4 和 DNS，网络未加密。"
        else
            set messageText to "扫描后 90 秒内可选择一个开放网络测试，保留当前默认网络。"
        end if
    else if operation is "list" then
        set commandLine to "list '*'"
        set messageText to "使用 MT7922 扫描附近的 2.4 GHz 和 5 GHz 网络。"
    else if operation is "scoped" then
        set commandLine to "scoped " & networkName
        set messageText to "连接开放网络，仅启用限定接口，保留当前默认网络。"
    else if operation is "online" then
        set commandLine to "online " & networkName
        set messageText to "连接开放网络「" & (item 3 of args) & "」，切换系统默认 IPv4 和 DNS。此网络未加密，可能影响现有连接。"
    else
        error "未知操作"
    end if
    set diagnosticMode to "standard"
    if (count of args) > 7 then error "诊断参数过多"
    if (count of args) ≥ 5 then set diagnosticMode to item 5 of args
    if diagnosticMode is not "standard" and diagnosticMode is not "queues" and diagnosticMode is not "rates" and diagnosticMode is not "windows" then error "未知诊断参数"
    if operation is not "scoped" and diagnosticMode is not "standard" then error "诊断仅供限定接口测试"
    set diagnostic to "unset MTK_QUEUE_TEST MTK_SCOPED_RATE_TEST MTK_CHANNEL MTK_BAND MTK_TEST_BSSID MTK_PREFERRED_AP MTK_RECONNECT MTK_PSK_FILE; "
    if reconnect then
        set diagnostic to diagnostic & "export MTK_RECONNECT=1; "
        set messageText to messageText & " 接入点断开后，本次最多自动重连三次。"
    end if
    if (count of args) ≥ 6 then
        if operation is not "online" and operation is not "scoped" then error "扫描不支持固定接入点"
        set apChoice to item 6 of args
        if apChoice is "" then
            -- no fixed AP or channel
        else if apChoice starts with "channel:" then
            set chosenChannel to (text 9 thru -1 of apChoice) as integer
            if chosenChannel ≥ 1 and chosenChannel ≤ 13 then
                set diagnostic to diagnostic & "export MTK_BAND=2; "
            else if chosenChannel is in {36, 40, 44, 48, 52, 56, 60, 64, 149, 153, 157, 161, 165} then
                set diagnostic to diagnostic & "export MTK_BAND=5; "
            else
                error "不支持该信道"
            end if
            set diagnostic to diagnostic & "export MTK_CHANNEL=" & (chosenChannel as text) & "; "
        else if apChoice starts with "prefer:" then
            if operation is not "online" then error "仅系统连接支持优先接入点"
            set diagnostic to diagnostic & "export MTK_PREFERRED_AP=" & quoted form of (text 8 thru -1 of apChoice) & "; "
        else
            set diagnostic to diagnostic & "export MTK_TEST_BSSID=" & quoted form of apChoice & "; "
        end if
    end if
    if (count of args) is 7 then
        set pskArg to item 7 of args
        if pskArg starts with "psk:/var/tmp/mtk-psk." then
            set pskPath to text 5 thru -1 of pskArg
            set diagnostic to diagnostic & "export MTK_PSK_FILE=" & quoted form of pskPath & "; "
        else
            error "无效的 WPA2 密码参数"
        end if
    end if
    if operation is "scoped" then
        if diagnosticMode is "windows" then set diagnostic to diagnostic & "export MTK_DATA_RATE=12; "
        if diagnosticMode is "queues" then set diagnostic to diagnostic & "export MTK_QUEUE_TEST=\"$log.be\"; "
        if diagnosticMode is "rates" then set diagnostic to diagnostic & "export MTK_SCOPED_RATE_TEST=rates; "
    end if
    set launchCommand to "log=$(mktemp /var/tmp/mtk-menu.XXXXXXXX) || exit 1; exec 3>\"$log\" || exit 1; chown " & ownerID & " \"$log\" || exit 1; export MTK_CANCEL_PATH=\"$log.stop\"; " & diagnostic & "/bin/bash session.sh " & commandLine & " </dev/null >&3 2>&1 & echo $! \"$log\""
    return do shell script prefix & launchCommand with administrator privileges with prompt messageText
end run
