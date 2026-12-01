const C3 = globalThis.C3;
// Helper function for screenshots
function ArrayBufferToBase64(arrayBuffer) {
    let binaryStr = '';
    const uint8arr = new Uint8Array(arrayBuffer);
    for (let i = 0, len = uint8arr.byteLength; i < len; ++i) {
        binaryStr += String.fromCharCode(uint8arr[i]);
    }
    return self.btoa(binaryStr);
}
const VALID_OVERLAY_OPTIONS = ["friends", "community", "players", "settings", "official-game-group", "stats", "achievements"];
const VALID_LEADERBOARD_DATA_TYPES = new Set(["global", "global-around-user", "friends"]);
const STEAM_HARDWARE_TYPES = ["none", "steam-deck", "steam-machine", "steam-frame"];
class Steamworks_ExtInstance extends globalThis.ISDKInstanceBase {
    // Steam properties
    #isAvailable = false;
    #steamMode = "";
    // Number corresponding to ESteamHardwareType from Steamworks SDK:
    // 0 = none, 1 = Steam Deck, 2 = Steam Machine, 3 = Steam Frame
    // Note the array STEAM_HARDWARE_TYPES must also match this.
    #isRunningOnSteamHardware = 0;
    #isRunningUnderProton = false;
    #isSteamInBigPictureMode = false;
    #accountId = 0;
    #steamId64Bit = "";
    #staticAccountKey = "";
    #appOwnerAccountId = 0;
    #appOwnerSteamId64Bit = "";
    #appOwnerStaticAccountKey = "";
    #personaName = "";
    #playerSteamLevel = 0;
    #appId = 0;
    #steamUILanguage = "";
    #currentGameLanguage = "";
    _availableGameLanguages = ""; // note returned by an expression so is public
    #dlcSet = new Set();
    // For running callbacks while loading
    #loadingTimerId = -1;
    // Achievement state
    #achievementIsAchieved = false;
    #achievementUnlockTime = 0;
    // Leaderboards state
    #leaderboardData = new Map();
    // For triggers. Note as these are read externally they are left as public properties
    // but with an underscore to indicate internal use.
    _triggerAchievement = "";
    _triggerStatName = "";
    _triggerStatValue = 0;
    _triggerAppId = 0;
    _triggerLeaderboardName = "";
    _triggerDidScoreChange = false;
    _triggerGlobalRankNew = 0;
    _triggerGlobalRankPrevious = 0;
    // Authentication
    #hAuthTicket = 0;
    #ticketHexStr = "";
    constructor() {
        // Set "scirra-steam" component ID, matching the same component ID set by the wrapper extension.
        super({ wrapperComponentId: "scirra-steam" });
        // Note the properties for App ID and development mode are not read here - instead they are exported
        // to the package.json file with the call to SetWrapperExportProperties(). The wrapper extension
        // then reads these values and sends the app ID when responding to the "init" message.
        // Listen for events from wrapper extension.
        this._addWrapperMessageHandlers([
            ["on-game-overlay-activated", e => this.#onGameOverlayActivated(e)],
            ["on-dlc-installed", e => this.#onDlcInstalled(e)],
            ["screenshot-requested", () => this.#onScreenshotRequested()]
        ]);
        // Corresponding wrapper extension is available
        if (this._isWrapperExtensionAvailable()) {
            // Run async init during loading.
            this.runtime.sdk.addLoadPromise(this.#init());
            // Steamworks needs the app to regularly call SteamAPI_RunCallbacks(), which is done by sending
            // the "run-callbacks" message every tick. However Construct's Tick() callback only starts
            // once the loading screen finishes. In order to allow Steam to continue running callbacks while
            // the loading screen is showing (necessary for features like the overlay), set a timer to
            // run callbacks every 20ms until the first tick, which clears the timer.
            this.#loadingTimerId = globalThis.setInterval(() => this.#tick(), 20);
            this._setTicking(true);
        }
    }
    async #init() {
        // Send init message to wrapper extension and wait for result.
        // Pass the app ID specified in properties to optionally tell Steam which app ID to use.
        const result_ = await this._sendWrapperExtensionMessageAsync("init");
        const result = result_;
        // Check availability of Steam features.
        this.#isAvailable = !!result["isAvailable"];
        // If available, read the other initialization properties sent from the extension.
        if (this.#isAvailable) {
            this.#steamMode = result["steamMode"];
            this.#isRunningOnSteamHardware = result["isRunningOnSteamHardware"];
            this.#isRunningUnderProton = result["isRunningUnderProton"];
            this.#isSteamInBigPictureMode = result["isSteamInBigPictureMode"];
            this.#personaName = result["personaName"];
            this.#accountId = result["accountId"];
            this.#steamId64Bit = result["steamId64Bit"];
            this.#staticAccountKey = result["staticAccountKey"];
            this.#appOwnerAccountId = result["appOwnerAccountId"];
            this.#appOwnerSteamId64Bit = result["appOwnerSteamId64Bit"];
            this.#appOwnerStaticAccountKey = result["appOwnerStaticAccountKey"];
            this.#playerSteamLevel = result["playerSteamLevel"];
            this.#appId = result["appId"];
            this.#steamUILanguage = result["steamUILanguage"];
            this.#currentGameLanguage = result["currentGameLanguage"];
            this._availableGameLanguages = result["availableGameLanguages"];
            // When exporting with Steam mode "overlay", also activate the D3D11 overlay extension (if available).
            // Note this is only supported with r457+, as it requires the host input processing change
            // for Windows WebView2 in r450, but constructVersionCode was only added in r457, so this
            // check will only actually verify it is r457+.
            if (this.#steamMode === "overlay") {
                if (this.runtime.sdk.constructVersionCode >= 45700) {
                    this.runtime.sdk.sendWrapperExtensionMessage("d3d11-overlay", "create-overlay", ["always-showing-transparent"]);
                }
                else {
                    console.warn("[Steamworks] The chosen overlay mode will not take effect as it requires r457+.");
                }
            }
        }
    }
    _release() {
        super._release();
    }
    _tick() {
        // On the first tick, clear the timer running callbacks for the loading screen.
        if (this.#loadingTimerId !== -1) {
            globalThis.clearInterval(this.#loadingTimerId);
            this.#loadingTimerId = -1;
        }
        this.#tick();
    }
    #tick() {
        if (this.#steamMode === "overlay") {
            // Tell the D3D11 overlay extension to tick
            this.runtime.sdk.sendWrapperExtensionMessage("d3d11-overlay", "tick");
        }
        // Tell Steam extension to call SteamAPI_RunCallbacks().
        this._sendWrapperExtensionMessage("run-callbacks");
    }
    // NOTE: implemented but currently non-functional
    #onGameOverlayActivated(e) {
        const isShowing = e["isShowing"];
        // Dispatch scripting event and fire appropriate trigger
        // TypeScript note: cast to 'any' to add custom properties
        const overlayActivatedEvent = new C3.Event("overlay-activated", false);
        overlayActivatedEvent.isShowing = isShowing;
        this.dispatchEvent(overlayActivatedEvent);
        if (isShowing)
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGameOverlayShown);
        else
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGameOverlayHidden);
        if (this.#steamMode === "overlay") {
            // Tell the D3D11 overlay extension about the change in overlay state
            this.runtime.sdk.sendWrapperExtensionMessage("d3d11-overlay", "set-showing", [isShowing]);
        }
    }
    #onDlcInstalled(e) {
        this._triggerAppId = e["appId"];
        this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnDLCInstalled);
        this._triggerAppId = 0;
    }
    async #onScreenshotRequested() {
        // Request the runtime save the canvas to an image
        const blob = await this.runtime.saveCanvasImage();
        // Decode the image to an ImageBitmap
        const imageBitmap = await createImageBitmap(blob);
        const width = imageBitmap.width;
        const height = imageBitmap.height;
        // Create a canvas and extract ImageData from it. Use an OffscreenCanvas
        // as this may be running in a worker.
        const canvas = new OffscreenCanvas(width, height);
        const ctx = canvas.getContext("2d");
        ctx.drawImage(imageBitmap, 0, 0, width, height);
        const imageData = ctx.getImageData(0, 0, width, height);
        // The returned image data is in RGBA format, whereas Steam wants data in RGB format.
        // Create a Uint8Array with just RGB data, leaving out the alpha channel.
        const rgbaData = imageData.data;
        const rgbData = new Uint8Array(3 * width * height);
        for (let i = 0, len = rgbaData.length / 4; i < len; ++i) {
            const src = i * 4;
            const dest = i * 3;
            rgbData[dest + 0] = rgbaData[src + 0];
            rgbData[dest + 1] = rgbaData[src + 1];
            rgbData[dest + 2] = rgbaData[src + 2];
        }
        // Convert RGB data to base64 and send to wrapper extension
        const dataBase64 = ArrayBufferToBase64(rgbData.buffer);
        this._sendWrapperExtensionMessage("screenshot-data", [dataBase64, width, height]);
    }
    _showOverlay(option) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("show-overlay", [option]);
    }
    _showOverlayURL(url, modal) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("show-overlay-url", [url, modal]);
    }
    _showOverlayInviteDialog(lobbyId) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("show-overlay-invite-dialog", [lobbyId]);
    }
    _getAchievementIsAchieved() {
        return this.#achievementIsAchieved;
    }
    _getAchievementUnlockTime() {
        return this.#achievementUnlockTime;
    }
    async #getSteamLeaderboardData(leaderboardName) {
        // Check if already obtained handle for this leaderboard name
        let data = this.#leaderboardData.get(leaderboardName);
        if (data)
            return data;
        // Otherwise request the Steam leaderboard handle from the wrapper extension, and cache
        // it for further calls.
        const result = (await this._sendWrapperExtensionMessageAsync("find-leaderboard", [leaderboardName]));
        if (result["isOk"]) {
            data = {
                name: leaderboardName,
                hSteamLeaderboard: result["hSteamLeaderboard"],
                entries: []
            };
            this.#leaderboardData.set(leaderboardName, data);
            return data;
        }
        else {
            throw new Error(`cannot find leaderboard '${leaderboardName}'`);
        }
    }
    // Helper methods for expressions
    _getLeaderboardEntryCount(leaderboardName) {
        const data = this.#leaderboardData.get(leaderboardName);
        return data?.entries.length ?? 0;
    }
    _getLeaderboardEntryAt(leaderboardName, index) {
        index = Math.floor(index);
        const data = this.#leaderboardData.get(leaderboardName);
        if (!data || index < 0 || index >= data.entries.length)
            return null;
        return data.entries[index];
    }
    _saveToJson() {
        return {
        // data to be saved for savegames
        };
    }
    _loadFromJson(o) {
        // load state for savegames
    }
    /////////////////////////////
    // Public script interface
    get isAvailable() {
        return this.#isAvailable;
    }
    get isRunningOnSteamDeck() {
        return this.#isRunningOnSteamHardware === 1;
    }
    get runningOnSteamHardware() {
        // return as string, e.g. "steam-deck"
        return STEAM_HARDWARE_TYPES[this.#isRunningOnSteamHardware];
    }
    get isRunningUnderProton() {
        return this.#isRunningUnderProton;
    }
    get isSteamInBigPictureMode() {
        return this.#isSteamInBigPictureMode;
    }
    get personaName() {
        return this.#personaName;
    }
    get accountId() {
        return this.#accountId;
    }
    get steamId64Bit() {
        return this.#steamId64Bit;
    }
    get staticAccountKey() {
        return this.#staticAccountKey;
    }
    get appOwnerAccountId() {
        return this.#appOwnerAccountId;
    }
    get appOwnerSteamId64Bit() {
        return this.#appOwnerSteamId64Bit;
    }
    get appOwnerStaticAccountKey() {
        return this.#appOwnerStaticAccountKey;
    }
    get playerSteamLevel() {
        return this.#playerSteamLevel;
    }
    get appId() {
        return this.#appId;
    }
    get steamUILanguage() {
        return this.#steamUILanguage;
    }
    get currentGameLanguage() {
        return this.#currentGameLanguage;
    }
    // For the public script API use a method that returns an array, splitting the
    // comma-separated string
    getAvailableGameLanguages() {
        return this._availableGameLanguages.split(",");
    }
    showOverlay(optionStr) {
        const option = VALID_OVERLAY_OPTIONS.indexOf(optionStr);
        if (option === -1)
            throw new Error(`invalid overlay option '${optionStr}'`);
        this._showOverlay(option);
    }
    showOverlayURL(url, modal) {
        this._showOverlayURL(url, modal);
    }
    showOverlayInviteDialog(lobbyId) {
        this._showOverlayInviteDialog(lobbyId);
    }
    async unlockAchievement(achievement) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = (await this._sendWrapperExtensionMessageAsync("set-achievement", [achievement]));
        this._triggerAchievement = achievement;
        const isOk = result["isOk"];
        if (isOk) {
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyAchievementUnlockSuccess);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAchievementUnlockSuccess);
        }
        else {
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyAchievementUnlockError);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAchievementUnlockError);
        }
        // Return result for script interface
        return isOk;
    }
    async clearAchievement(achievement) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = (await this._sendWrapperExtensionMessageAsync("clear-achievement", [achievement]));
        // Just log result as this is primarily for testing purposes
        const isOk = result["isOk"];
        if (isOk) {
            console.info(`[Steamworks-Ext] Cleared achievement '${achievement}'`);
        }
        else {
            console.warn(`[Steamworks-Ext] Failed to clear achievement '${achievement}'`);
        }
        // Return result for script interface
        return isOk;
    }
    async getAchievementInfo(achievement) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = (await this._sendWrapperExtensionMessageAsync("get-achievement-info", [achievement]));
        this._triggerAchievement = achievement;
        const isOk = result["isOk"];
        if (isOk) {
            const isAchieved = result["isAchieved"];
            const unlockTime = result["unlockTime"];
            this.#achievementIsAchieved = isAchieved;
            this.#achievementUnlockTime = unlockTime;
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyGetAchievementInfoSuccess);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGetAchievementInfoSuccess);
            // Return result for script interface
            return { isAchieved, unlockTime };
        }
        else {
            console.warn(`[Steamworks-Ext] Failed to get achievement '${achievement}' info`);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyGetAchievementInfoError);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGetAchievementInfoError);
            return null; // return result for script interface
        }
    }
    async setStat(name, value, type) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const isInt = (type === "integer");
        const result = (await this._sendWrapperExtensionMessageAsync("set-stat", [name, value, isInt]));
        const isOk = result["isOk"];
        if (!isOk) {
            console.error(`[Steamworks-Ext] Failed to set stat '${name}'`);
        }
    }
    async getStat(name, type) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const isInt = (type === "integer");
        const result = (await this._sendWrapperExtensionMessageAsync("get-stat", [name, isInt]));
        const isOk = result["isOk"];
        if (isOk) {
            const value = result["result"];
            this._triggerStatName = name;
            this._triggerStatValue = value;
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyGetStat);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGetStat);
            // Return result for script interface
            return value;
        }
        else {
            console.error(`[Steamworks-Ext] Failed to get stat '${name}'`);
            return null; // return result for script interface
        }
    }
    async storeStats() {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = await this._sendWrapperExtensionMessageAsync("store-stats");
        const isOk = result["isOk"];
        if (!isOk) {
            console.error(`[Steamworks-Ext] Failed to store stats`);
        }
    }
    async resetAllStats(achievementsToo) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = await this._sendWrapperExtensionMessageAsync("reset-all-stats", [Boolean(achievementsToo)]);
        const isOk = result["isOk"];
        if (!isOk) {
            console.error(`[Steamworks-Ext] Failed to reset all stats`);
        }
    }
    async uploadLeaderboardScore(leaderboardName, score, forceUpdate) {
        if (!this.#isAvailable)
            throw new Error("not available");
        try {
            // First get the leaderboard data, which ensures the Steam leaderboard handle is available
            const data = await this.#getSteamLeaderboardData(leaderboardName);
            // Use the Steam leaderboard handle to perform the score upload
            const result = (await this._sendWrapperExtensionMessageAsync("upload-leaderboard-score", [data.hSteamLeaderboard, score, forceUpdate]));
            if (result["isOk"]) {
                // Read back result values
                const submittedScore = result["score"];
                const didScoreChange = result["didScoreChange"];
                const globalRankNew = result["globalRankNew"];
                const globalRankPrevious = result["globalRankPrevious"];
                // Fire triggers for event system
                this._triggerLeaderboardName = leaderboardName;
                this._triggerDidScoreChange = didScoreChange;
                this._triggerGlobalRankNew = globalRankNew;
                this._triggerGlobalRankPrevious = globalRankPrevious;
                this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyUploadLeaderboardScoreSuccess);
                this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnUploadLeaderboardScoreSuccess);
                // Return value for script API
                return {
                    score: submittedScore,
                    didScoreChange,
                    globalRankNew,
                    globalRankPrevious
                };
            }
            else {
                throw new Error(`failed to upload leaderboard '${leaderboardName}' score`);
            }
        }
        catch (err) {
            console.warn(`[Steamworks] Error uploading leaderboard score: `, err);
            // Fire error triggerd for event system
            this._triggerLeaderboardName = leaderboardName;
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyUploadLeaderboardScoreError);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnUploadLeaderboardScoreError);
            // Rethrow exception for scripting
            throw err;
        }
    }
    async downloadLeaderboardEntries(leaderboardName, dataType, start, end) {
        if (!this.#isAvailable)
            throw new Error("not available");
        if (!VALID_LEADERBOARD_DATA_TYPES.has(dataType))
            throw new Error("invalid dataType");
        try {
            // First get the leaderboard data, which ensures the Steam leaderboard handle is available
            const data = await this.#getSteamLeaderboardData(leaderboardName);
            // Use the Steam leaderboard handle to request to download the leaderboard entries
            const result = (await this._sendWrapperExtensionMessageAsync("download-leaderboard-entries", [data.hSteamLeaderboard, dataType, start, end]));
            if (!result["isOk"])
                throw new Error(`failed to download leaderboard '${leaderboardName}' entries`);
            // Once the leaderboard entries are downloaded, the wrapper extension provides an additional handle for
            // reading the resulting entries, as well as the entry count.
            const hSteamLeaderboardEntries = result["hSteamLeaderboardEntries"];
            const entryCount = result["entryCount"];
            // Before reading the entries, create an array with the appropriate number of entries in an empty state.
            const entries = [];
            for (let i = 0; i < entryCount; ++i) {
                entries.push({ personaName: "", globalRank: 0, score: 0 });
            }
            // Each entry must be read with an individual "get-leaderboard-entry" message to the wrapper extension
            // using the obtained leaderboard entry handle. Each message is async, but they can all be sent in parallel,
            // writing the result in to the corresponding index in the pre-filled entries array, ensuring the sequence
            // is preserved even if promises resolve in an unpredictable order.
            const promises = [];
            for (let i = 0; i < entryCount; ++i) {
                // Note this uses an IIAFE
                promises.push((async () => {
                    const result = (await this._sendWrapperExtensionMessageAsync("get-leaderboard-entry", [hSteamLeaderboardEntries, i]));
                    if (!result["isOk"])
                        throw new Error(`invalid leaderboard entry`);
                    const entry = entries[i];
                    entry.personaName = result["personaName"];
                    entry.globalRank = result["globalRank"];
                    entry.score = result["score"];
                })());
            }
            // Wait for all entry reads to complete in parallel
            await Promise.all(promises);
            // Cache entries in the leaderboard data for returning in expressions
            data.entries = entries;
            // Fire success triggers for event system
            this._triggerLeaderboardName = leaderboardName;
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyDownloadLeaderboardEntriesSuccess);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnDownloadLeaderboardEntriesSuccess);
            // Return value for script API
            return {
                entries
            };
        }
        catch (err) {
            console.warn(`[Steamworks] Error downloading leaderboard entries: `, err);
            // Fire error triggers for event system
            this._triggerLeaderboardName = leaderboardName;
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnAnyDownloadLeaderboardEntriesError);
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnDownloadLeaderboardEntriesError);
            // Rethrow exception for scripting
            throw err;
        }
    }
    async checkDlcInstalled(appIds) {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = (await this._sendWrapperExtensionMessageAsync("is-dlc-installed", [appIds.map(id => String(id)).join(",")]));
        const isOk = result["isOk"];
        if (isOk) {
            const resultArr = result["results"].split(",");
            for (let i = 0, len = resultArr.length; i < len; ++i) {
                const result = resultArr[i];
                const isInstalled = (result === "true");
                const appId = appIds[i];
                if (appId) {
                    if (isInstalled)
                        this.#dlcSet.add(appId);
                    else
                        this.#dlcSet.delete(appId);
                }
            }
        }
        // Trigger 'On DLC installed check complete'
        this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnDLCInstalledCheckComplete);
        // Return result for script interface
        return isOk;
    }
    isDlcInstalled(appId) {
        return this.#dlcSet.has(appId);
    }
    installDlc(appId) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("install-dlc", [appId]);
    }
    uninstallDlc(appId) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("uninstall-dlc", [appId]);
    }
    async getAuthTicketForWebApi(identity = "") {
        if (!this.#isAvailable)
            throw new Error("not available");
        const result = (await this._sendWrapperExtensionMessageAsync("get-auth-ticket-for-web-api", [identity]));
        if (result["isOk"]) {
            this.#hAuthTicket = result["authTicket"];
            this.#ticketHexStr = result["ticketHexStr"];
            // Fire success trigger
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGetAuthTicketForWebApiSuccess);
            // Return obtained ticket details for script API
            return {
                authTicket: this.#hAuthTicket,
                ticketHexStr: this.#ticketHexStr
            };
        }
        else {
            // Fire failure trigger
            this._trigger(C3.Plugins.Steamworks_Ext.Cnds.OnGetAuthTicketForWebApiError);
            // Reject returned promise
            throw new Error("getAuthTicketForWebApi failed");
        }
    }
    get authTicket() {
        return this.#hAuthTicket;
    }
    get ticketHexStr() {
        return this.#ticketHexStr;
    }
    cancelAuthTicket(authTicket) {
        if (!this.#isAvailable)
            return;
        // If the last held auth ticket is cancelled, clear it.
        if (authTicket === this.#hAuthTicket)
            this.#hAuthTicket = 0;
        this._sendWrapperExtensionMessage("cancel-auth-ticket", [authTicket]);
    }
    setRichPresence(key, value) {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("set-rich-presence", [key, value]);
    }
    clearRichPresence() {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("clear-rich-presence");
    }
    triggerScreenshot() {
        if (!this.#isAvailable)
            return;
        this._sendWrapperExtensionMessage("trigger-screenshot");
    }
}
;
C3.Plugins.Steamworks_Ext.Instance = Steamworks_ExtInstance;
export {};
