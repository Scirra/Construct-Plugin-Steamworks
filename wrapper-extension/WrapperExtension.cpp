
#include "pch.h"
#include "WrapperExtension.h"

#include "json.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <stdlib.h>		// for setenv()
#endif

const char* COMPONENT_ID = "scirra-steam";

//////////////////////////////////////////////////////
// Boilerplate stuff
WrapperExtension* g_Extension = nullptr;

// Main DLL export function to initialize extension.
extern "C" {
	DLLEXPORT IExtension* WrapperExtInit(IApplication* iApplication)
	{
		g_Extension = new WrapperExtension(iApplication);
		return g_Extension;
	}
}

// Helper method to call HandleWebMessage() with more useful types, as OnWebMessage() must deal with
// plain-old-data types for crossing a DLL boundary.
void WrapperExtension::OnWebMessage(const char* messageId_, size_t paramCount, const ExtensionParameterPOD* paramArr, double asyncId)
{
	HandleWebMessage(messageId_, UnpackExtensionParameterArray(paramCount, paramArr), asyncId);
}

void WrapperExtension::SendWebMessage(const std::string& messageId, const std::map<std::string, ExtensionParameter>& params, double asyncId)
{
	std::vector<NamedExtensionParameterPOD> paramArr = PackNamedExtensionParameters(params);
	iApplication->SendWebMessage(messageId.c_str(), paramArr.size(), paramArr.empty() ? nullptr : paramArr.data(), asyncId);
}

// Helper method for sending a response to an async message (when asyncId is not -1.0).
// In this case the message ID is not used, so this just calls SendWebMessage() with an empty message ID.
void WrapperExtension::SendAsyncResponse(const std::map<std::string, ExtensionParameter>& params, double asyncId)
{
	SendWebMessage("", params, asyncId);
}

//////////////////////////////////////////////////////
// WrapperExtension
WrapperExtension::WrapperExtension(IApplication* iApplication_)
	: iApplication(iApplication_),
	  didSteamInitOk(false),
	  pendingAuthTicketForWebApiAsyncId(-1),
	  pendingFindLeaderboardAsyncId(-1),
	  pendingUploadLeaderboardScoreAsyncId(-1),
	  pendingDownloadLeaderboardEntriesAsyncId(-1)
{
	LogMessage("Loaded extension");

	// Tell the host application the SDK version used. Don't change this.
	iApplication->SetSdkVersion(WRAPPER_EXT_SDK_VERSION);

	// Register the "scirra-steam" component for JavaScript messaging
	iApplication->RegisterComponentId(COMPONENT_ID);
}

void WrapperExtension::Init()
{
	// Called during startup after all other extensions have been loaded.
	// Parse the content of package.json and read the exported app ID and development mode properties.
	// These are exported with the SetWrapperExportProperties() method and end up in package.json like this:
	//{
	//	...
	//	"exported-properties": {
	//		"scirra-steam": {
	//			"app-id": "480",
	//			"development-mode": true
	//		}
	//	}
	//}
	// Note the app ID is a string.
	std::string appId;
	bool isDevelopmentMode = false;

	try {
		auto packageJson = nlohmann::json::parse(iApplication->GetPackageJsonContent());
		const auto& steamProps = packageJson["exported-properties"][COMPONENT_ID];
		appId = steamProps["app-id"].get<std::string>();
		TrimString(appId);
		isDevelopmentMode = steamProps["development-mode"].get<bool>();

		// Read the Steam mode chosen on export.
		// This is only set in newer versions of Construct so if not specified leave steamMode as an empty string.
		const auto& settingsJson = packageJson["settings"];
		if (settingsJson.contains("steam-mode"))
			steamMode = settingsJson["steam-mode"].get<std::string>();

		std::stringstream ss;
		ss << "Parsed package JSON (app ID " << appId << ", development mode " << isDevelopmentMode << ", Steam mode " << steamMode << ")";
		LogMessage(ss.str());
	}
	catch (...)
	{
		LogMessage("Failed to read properties package JSON");
		return;
	}

	InitSteamworksSDK(appId, isDevelopmentMode);
}

void WrapperExtension::Release()
{
	LogMessage("Releasing extension");

	if (didSteamInitOk)
	{
		// Destroy SteamCallbacks class.
		steamCallbacks.reset(nullptr);

		// Shut down Steam API.
		SteamAPI_Shutdown();
	}
}

void WrapperExtension::InitSteamworksSDK(const std::string& initAppId, bool isDevelopmentMode)
{
	// Before calling SteamAPI_Init(), check if the plugin has an app ID set.
	if (!initAppId.empty())
	{
		// If development mode is set and an app ID is provided, then store the app ID
		// in the SteamAppId environment variable for this process. This is undocumented but
		// works OK and is used in other Steam codebases, and is a more convenient way to specify
		// the app ID during testing than having to use steam_appid.txt. Without this (if no
		// app ID is provided, or if development mode is turned off for release) then Steam will
		// determine the app ID automatically (including checking steam_appid.txt if anyone
		// prefers using that), but initialization will fail if Steam cannot determine any app ID.
		if (isDevelopmentMode)
		{
#ifdef _WIN32
			std::wstring initAppIdW = Utf8ToWide(initAppId);
			SetEnvironmentVariable(L"SteamAppId", initAppIdW.c_str());
#else
			setenv("SteamAppId", initAppId.c_str(), 1);
#endif
		}
		else
		{
			// When not in development mode, call SteamAPI_RestartAppIfNecessary() with the
			// provided app ID and quit the app if it returns true. This requires the app ID
			// as a number, so convert the string to a number (ignoring any exception). 
			// The presence of the SteamAppId environment variable (or steam_appid.txt)
			// suppresses SteamAPI_RestartAppIfNecessary() returning true, so this is
			// only done if the development mode setting is turned off.
			uint32 appId = 0;
			try {
				appId = std::stoul(initAppId);
			}
			catch (...)
			{
				appId = 0;				// ignore exception
			}

			if (appId != 0 && SteamAPI_RestartAppIfNecessary(appId))
			{
				LogMessage("SteamAPI_RestartAppIfNecessary() returned true; quitting app");
#ifdef _WIN32
				PostQuitMessage(0);
#else
				exit(0);
#endif

				// There's no point doing anything else now the app is quitting, so return.
				return;
			}
		}
	}

	// Initialize the Steam API.
	didSteamInitOk = SteamAPI_Init();
	if (didSteamInitOk)
	{
		LogMessage("Steam API initialized successfully");
	}
	else
	{
		LogMessage("Steam API failed to initialize");
	}
}

void WrapperExtension::LogMessage(const std::string& msg)
{
	// Log messages both to the browser console with the LogToConsole() method, and also to the debug output
	// with the DebugLog() helper function, to ensure whichever log we're looking at includes the log messages.
	std::stringstream ss;
	ss << "[Steamworks] " << msg;
	iApplication->LogToConsole(IApplication::LogLevel::normal, ss.str().c_str());
	
	// Add trailing newline for debug output
	ss << "\n";
	DebugLog(ss.str().c_str());
}

#ifdef _WIN32
void WrapperExtension::OnMainWindowCreated(HWND hWnd)
{
}
#else
void WrapperExtension::OnMainWindowCreated()
{
}
#endif

void WrapperExtension::OnGameOverlayActivated(bool isShowing)
{
	// Send message to JavaScript to fire overlay trigger.
	SendWebMessage("on-game-overlay-activated", {
		{ "isShowing", isShowing }
	});
}

void WrapperExtension::OnUserStatsReceived(EResult eResult)
{
	// Not currently used. Could be used to check RequestCurrentStats() completed successfully.
	LogMessage("On user stats received");
}

void WrapperExtension::OnUserStatsStored(EResult eResult)
{
	// Not currently used. Could be used to check StoreStats() completed successfully.
}

void WrapperExtension::OnDLCInstalledCallback(AppId_t appId)
{
	// Send message to JavaScript to fire corresponding trigger.
	SendWebMessage("on-dlc-installed", {
		{ "appId", static_cast<double>(appId) }
	});
}

// For handling a message sent from JavaScript.
// This method mostly just unpacks parameters and calls a dedicated method to handle the message.
void WrapperExtension::HandleWebMessage(const std::string& messageId, const std::vector<ExtensionParameter>& params, double asyncId)
{
	if (messageId == "init")
	{
		OnInitMessage(asyncId);
	}
	else if (messageId == "run-callbacks")
	{
		SteamAPI_RunCallbacks();
	}
	else if (messageId == "show-overlay")
	{
		size_t option = static_cast<size_t>(params[0].GetNumber());

		OnShowOverlayMessage(option);
	}
	else if (messageId == "show-overlay-url")
	{
		const std::string& url = params[0].GetString();
		bool isModal = params[1].GetBool();

		OnShowOverlayURLMessage(url, isModal);
	}
	else if (messageId == "show-overlay-invite-dialog")
	{
		const std::string& steamIdLobbyStr = params[0].GetString();

		OnShowOverlayInviteDialog(steamIdLobbyStr);
	}
	else if (messageId == "set-achievement")
	{
		const std::string& name = params[0].GetString();

		OnSetAchievementMessage(name, asyncId);
	}
	else if (messageId == "clear-achievement")
	{
		const std::string& name = params[0].GetString();

		OnClearAchievementMessage(name, asyncId);
	}
	else if (messageId == "get-achievement-info")
	{
		const std::string& name = params[0].GetString();

		OnGetAchievementInfoMessage(name, asyncId);
	}
	else if (messageId == "set-stat")
	{
		const std::string& apiName = params[0].GetString();
		double value = params[1].GetNumber();
		bool isInt = params[2].GetBool();

		OnSetStat(apiName, value, isInt, asyncId);
	}
	else if (messageId == "get-stat")
	{
		const std::string& apiName = params[0].GetString();
		bool isInt = params[2].GetBool();

		OnGetStat(apiName, isInt, asyncId);
	}
	else if (messageId == "store-stats")
	{
		OnStoreStats(asyncId);
	}
	else if (messageId == "reset-all-stats")
	{
		bool achievementsToo = params[0].GetBool();

		OnResetAllStats(achievementsToo, asyncId);
	}
	else if (messageId == "is-dlc-installed")
	{
		const std::string& appIdStr = params[0].GetString();

		OnIsDLCInstalledMessage(appIdStr, asyncId);
	}
	else if (messageId == "install-dlc")
	{
		AppId_t appId = static_cast<AppId_t>(params[0].GetNumber());

		OnInstallDLCMessage(appId);
	}
	else if (messageId == "uninstall-dlc")
	{
		AppId_t appId = static_cast<AppId_t>(params[0].GetNumber());

		OnUninstallDLCMessage(appId);
	}
	else if (messageId == "get-auth-ticket-for-web-api")
	{
		const std::string& identity = params[0].GetString();

		OnGetAuthTicketForWebApi(identity, asyncId);
	}
	else if (messageId == "cancel-auth-ticket")
	{
		HAuthTicket hAuthTicket = static_cast<HAuthTicket>(params[0].GetNumber());

		OnCancelAuthTicket(hAuthTicket);
	}
	else if (messageId == "find-leaderboard")
	{
		const std::string& leaderboardName = params[0].GetString();

		OnFindLeaderboard(leaderboardName, asyncId);
	}
	else if (messageId == "upload-leaderboard-score")
	{
		const std::string& hSteamLeaderboardStr = params[0].GetString();
		int32_t score = static_cast<int32_t>(params[1].GetNumber());
		bool forceUpdate = params[2].GetBool();

		OnUploadLeaderboardScore(hSteamLeaderboardStr, score, forceUpdate, asyncId);
	}
	else if (messageId == "download-leaderboard-entries")
	{
		const std::string& hSteamLeaderboardStr = params[0].GetString();
		const std::string& dataRequestStr = params[1].GetString();
		int start = static_cast<int>(params[2].GetNumber());
		int end = static_cast<int>(params[3].GetNumber());

		OnDownloadLeaderboardEntries(hSteamLeaderboardStr, dataRequestStr, start, end, asyncId);
	}
	else if (messageId == "get-leaderboard-entry")
	{
		const std::string& hSteamLeaderboardEntriesStr = params[0].GetString();
		int index = static_cast<int>(params[1].GetNumber());

		OnGetLeaderboardEntry(hSteamLeaderboardEntriesStr, index, asyncId);
	}
	else if (messageId == "set-rich-presence")
	{
		const std::string& key = params[0].GetString();
		const std::string& value = params[1].GetString();

		OnSetRichPresence(key, value);
	}
	else if (messageId == "clear-rich-presence")
	{
		OnClearRichPresence();
	}
	else if (messageId == "trigger-screenshot")
	{
		OnTriggerScreenshot();
	}
	else if (messageId == "screenshot-data")
	{
		const std::string& base64data = params[0].GetString();
		int width = static_cast<int>(params[1].GetNumber());
		int height = static_cast<int>(params[2].GetNumber());

		OnScreenshotData(base64data, width, height);
	}
}

void WrapperExtension::OnInitMessage(double asyncId)
{
	// Note the actual initialization is done in InitSteamworksSDK(). This just sends the result
	// of initialization back to the Construct plugin.
	if (didSteamInitOk)
	{
		// Create SteamCallbacks class.
		// Note the Steamworks SDK documentation states that Steam should be initialized before creating
		// objects that listen for callbacks, which SteamCallbacks does, hence it being a separate class.
		steamCallbacks.reset(new SteamCallbacks(*this));

		// When the overlay workaround is in use, it will create a separate surface for the overlay
		// to render in to. This surface is the one captured by default for screenshots but it doesn't
		// have any interesting content in it. To work around this, hook the Steam screenshot event and
		// pass it to the Construct runtime to take a screenshot of the actual game content and return
		// it to the wrapper extension here.
		SteamScreenshots()->HookScreenshots(true);		// enables ScreenshotRequested_t events

		// Get current steam user ID for accessing account IDs
		CSteamID steamId = SteamUser()->GetSteamID();

		// Get app owner ID as well, since it can be different from the current user if accessing the
		// app via Family Sharing.
		CSteamID appOwnerId = SteamApps()->GetAppOwner();

		// Send init data back to JavaScript with key details from the API.
		SendAsyncResponse({
			{ "isAvailable",				true },
			{ "steamMode",					steamMode },

			// Note this returns ESteamHardwareType as a number to JavaScript.
			// 0 = none, 1 = Steam Deck, 2 = Steam Machine, 3 = Steam Frame
			{ "isRunningOnSteamHardware",	static_cast<double>(SteamUtils()->IsRunningOnSteamHardware()) },
			
			{ "isRunningUnderProton",		SteamUtils()->IsRunningUnderProton() },
			{ "isSteamInBigPictureMode",	SteamUtils()->IsSteamInBigPictureMode() },

			{ "personaName",				SteamFriends()->GetPersonaName() },
			{ "accountId",					static_cast<double>(steamId.GetAccountID()) },

			// Note the 64-bit Steam ID and static account key are uint64s which aren't guaranteed
			// to fit in JavaScript's number type (as a double has only 53 bits of integer precision).
			// So convert these to strings for passing to JavaScript.
			{ "steamId64Bit",				std::to_string(steamId.ConvertToUint64()) },
			{ "staticAccountKey",			std::to_string(steamId.GetStaticAccountKey()) },

			{ "playerSteamLevel",			static_cast<double>(SteamUser()->GetPlayerSteamLevel()) },

			// App owner account IDs, as per above
			{ "appOwnerAccountId",			static_cast<double>(appOwnerId.GetAccountID()) },
			{ "appOwnerSteamId64Bit",		std::to_string(appOwnerId.ConvertToUint64()) },
			{ "appOwnerStaticAccountKey",	std::to_string(appOwnerId.GetStaticAccountKey()) },

			{ "appId",						static_cast<double>(SteamUtils()->GetAppID()) },
			{ "steamUILanguage",			SteamUtils()->GetSteamUILanguage() },
			{ "currentGameLanguage",		SteamApps()->GetCurrentGameLanguage() },
			{ "availableGameLanguages",		SteamApps()->GetAvailableGameLanguages() }
		}, asyncId);
	}
	else
	{
		// If Steam did not initialize successfully none of the other details can be sent,
		// so just send a response with isAvailable set to false
		SendAsyncResponse({
			{ "isAvailable", false }
		}, asyncId);
	}
}

// String parameters for ActivateGameOverlay() in order they are specified by the addon
const char* overlayOptions[] = {
	"friends", "community", "players", "settings", "officialgamegroup", "stats", "achievements"
};

void WrapperExtension::OnShowOverlayMessage(size_t option)
{
	// The option is an index in to a combo matching the order of overlayOptions.
	size_t maxOpt = sizeof(overlayOptions) / sizeof(overlayOptions[0]);
	if (option >= maxOpt)
		return;
	
	SteamFriends()->ActivateGameOverlay(overlayOptions[option]);
}

void WrapperExtension::OnShowOverlayURLMessage(const std::string& url, bool isModal)
{
	SteamFriends()->ActivateGameOverlayToWebPage(url.c_str(),
		isModal ? k_EActivateGameOverlayToWebPageMode_Modal : k_EActivateGameOverlayToWebPageMode_Default);
}

void WrapperExtension::OnShowOverlayInviteDialog(const std::string& steamIdLobbyStr)
{
	// Convert string to uint64, then that to a CSteamID
	CSteamID steamId(std::stoull(steamIdLobbyStr));

	SteamFriends()->ActivateGameOverlayInviteDialog(steamId);
}

void WrapperExtension::OnSetAchievementMessage(const std::string& name, double asyncId)
{
	if (SteamUserStats()->SetAchievement(name.c_str()))
	{
		// Successfully set achievement. Proceed to immediately send the changed
		// achievement data for permanent storage.
		if (SteamUserStats()->StoreStats())
		{
			// Successfully sent store request. Note this isn't actually guaranteed to be
			// successful until a UserStatsStored_t callback comes back with a success result,
			// but due to the complexity of handling async code in C++ this just isn't checked,
			// so reaching this point is treated as a successful change of achievement.
			SendAsyncResponse({
				{ "isOk", true }
			}, asyncId);
			return;
		}
	}
	
	// If reached here then something above failed, so send a failure result.
	SendAsyncResponse({
		{ "isOk", false }
	}, asyncId);
}

void WrapperExtension::OnClearAchievementMessage(const std::string& name, double asyncId)
{
	// As with OnSetAchievementMessage() but calls ClearAchievement().
	if (SteamUserStats()->ClearAchievement(name.c_str()))
	{
		if (SteamUserStats()->StoreStats())
		{
			SendAsyncResponse({
				{ "isOk", true }
			}, asyncId);
			return;
		}
	}

	SendAsyncResponse({
		{ "isOk", false }
	}, asyncId);
}

void WrapperExtension::OnGetAchievementInfoMessage(const std::string& name, double asyncId)
{
	bool isAchieved = false;
	uint32_t unlockTime = 0;
	bool isOk = SteamUserStats()->GetAchievementAndUnlockTime(name.c_str(), &isAchieved, &unlockTime);

	SendAsyncResponse({
		{ "isOk", isOk },
		{ "isAchieved", isAchieved },
		// Note that in the Steamworks SDK the unlock time is in seconds since Jan 1 1970, whereas Construct/JavaScript
		// tend to use the convention of milliseconds since Jan 1 1970, so multiply the returned time by 1000
		// (also returning as a double to match the number type used by JavaScript).
		{ "unlockTime", static_cast<double>(unlockTime) * 1000.0 }
	}, asyncId);
}

void WrapperExtension::OnSetStat(const std::string& apiName, double data, bool isInt, double asyncId)
{
	bool isOk;
	if (isInt)
	{
		isOk = SteamUserStats()->SetStat(apiName.c_str(), static_cast<int32_t>(data));
	}
	else
	{
		isOk = SteamUserStats()->SetStat(apiName.c_str(), static_cast<float>(data));
	}

	SendAsyncResponse({
		{ "isOk", isOk }
	}, asyncId);
}

void WrapperExtension::OnGetStat(const std::string& apiName, bool isInt, double asyncId)
{
	// Note as JavaScript represents all numbers as double, the result is always returned as a double.
	double result;
	bool isOk;
	if (isInt)
	{
		int32_t data = 0;
		isOk = SteamUserStats()->GetStat(apiName.c_str(), &data);
		result = static_cast<double>(data);
	}
	else
	{
		float data = 0.0f;
		isOk = SteamUserStats()->GetStat(apiName.c_str(), &data);
		result = static_cast<double>(data);
	}

	SendAsyncResponse({
		{ "isOk", isOk },
		{ "result", result}
	}, asyncId);
}

void WrapperExtension::OnStoreStats(double asyncId)
{
	bool isOk = SteamUserStats()->StoreStats();

	SendAsyncResponse({
		{ "isOk", isOk }
	}, asyncId);
}

void WrapperExtension::OnResetAllStats(bool achievementsToo, double asyncId)
{
	bool isOk = SteamUserStats()->ResetAllStats(achievementsToo);

	SendAsyncResponse({
		{ "isOk", isOk }
	}, asyncId);
}

void WrapperExtension::OnIsDLCInstalledMessage(const std::string& appIdStr, double asyncId)
{
	std::vector<std::string> appIdArr = SplitString(appIdStr, ",");
	std::vector<std::string> results;

	for (auto i = appIdArr.begin(), end = appIdArr.end(); i != end; ++i)
	{
		AppId_t appId;
		try {
			appId = std::stoul(*i);
		}
		catch (...)
		{
			appId = 0;
		}

		results.push_back(appId != 0 && SteamApps()->BIsDlcInstalled(appId) ? "true" : "false");
	}

	SendAsyncResponse({
		{ "isOk", true },
		{ "results", JoinStrings(results, ",") }
	}, asyncId);
}

void WrapperExtension::OnInstallDLCMessage(AppId_t appId)
{
	SteamApps()->InstallDLC(appId);
}

void WrapperExtension::OnUninstallDLCMessage(AppId_t appId)
{
	SteamApps()->UninstallDLC(appId);
}

void WrapperExtension::OnGetAuthTicketForWebApi(const std::string& identity, double asyncId)
{
	// Save the pending async ID and wait for the GetTicketForWebApiResponse_t event, which then calls
	// OnGetTicketForWebApiResponse(). Note that as there does not appear to be any way to correlate
	// this call with the resulting event, this can only correctly handle one request at a time.
	// Therefore if another call is made while another is still pending, return a failure.
	if (pendingAuthTicketForWebApiAsyncId != -1)
	{
		LogMessage("GetAuthTicketForWebApi(): another call is in progress so failing");
		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	pendingAuthTicketForWebApiAsyncId = asyncId;

	// If the identity is an empty string, pass nullptr instead of a string to indicate none provided.
	SteamUser()->GetAuthTicketForWebApi(identity.empty() ? nullptr : identity.c_str());
}

void WrapperExtension::OnGetTicketForWebApiResponse(GetTicketForWebApiResponse_t* pCallback)
{
	// Use the asyncId from the call to OnGetAuthTicketForWebApi().
	double asyncId = pendingAuthTicketForWebApiAsyncId;
	pendingAuthTicketForWebApiAsyncId = -1;

	// If the asyncId is -1, then we weren't expecting this callback. Just log a message and bail out.
	if (asyncId == -1)
	{
		LogMessage("GetAuthTicketForWebApi() callback ignored due to no async id");
		return;
	}

	if (pCallback->m_eResult != k_EResultOK || pCallback->m_hAuthTicket == k_HAuthTicketInvalid)
	{
		// Handle failure result
		LogMessage("GetAuthTicketForWebApi() failed: EResult " + std::to_string(pCallback->m_eResult));

		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
	}
	else
	{
		// Success. Convert the ticket binary data to a hex string (validating the data looks OK).
		// Also note HAuthTicket is really a uint32 and so can safely be returned to JavaScript as a number.
		std::string ticketHexStr;
		if (pCallback->m_cubTicket > 0 && pCallback->m_cubTicket < GetTicketForWebApiResponse_t::k_nCubTicketMaxLength)
		{
			std::vector<uint8_t> ticketBytes(pCallback->m_rgubTicket, pCallback->m_rgubTicket + pCallback->m_cubTicket);
			ticketHexStr = BytesToHexString(ticketBytes);
		}

		SendAsyncResponse({
			{ "isOk", true },
			{ "authTicket", static_cast<double>(pCallback->m_hAuthTicket) },
			{ "ticketHexStr", ticketHexStr }
		}, asyncId);
	}
}

void WrapperExtension::OnCancelAuthTicket(HAuthTicket hAuthTicket)
{
	SteamUser()->CancelAuthTicket(hAuthTicket);
}

void WrapperExtension::OnFindLeaderboard(const std::string& leaderboardName, double asyncId)
{
	if (pendingFindLeaderboardAsyncId != -1)
	{
		LogMessage("OnFindLeaderboard(): another call is in progress so failing");
		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	pendingFindLeaderboardAsyncId = asyncId;

	SteamAPICall_t hSteamApiCall = SteamUserStats()->FindLeaderboard(leaderboardName.c_str());
	findLeaderboardCallResult.Set(hSteamApiCall, this, &WrapperExtension::OnFindLeaderboardResult);
}

void WrapperExtension::OnFindLeaderboardResult(LeaderboardFindResult_t* pCallback, bool bIOFailure)
{
	// Use the asyncId from the call to OnFindLeaderboard().
	double asyncId = pendingFindLeaderboardAsyncId;
	pendingFindLeaderboardAsyncId = -1;

	// If the asyncId is -1, then we weren't expecting this callback. Just log a message and bail out.
	if (asyncId == -1)
	{
		LogMessage("OnFindLeaderboardResult() callback ignored due to no async id");
		return;
	}

	if (bIOFailure || !pCallback->m_bLeaderboardFound)
	{
		LogMessage("OnFindLeaderboard(): error finding leaderboard");

		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	// Leaderboard found: return success. Pass hSteamLeaderboard back to JavaScript to make
	// further calls with. Note that SteamLeaderboard_t is a uint64 which is too large to
	// fit in JavaScript's standard number type, so pass it back as a string.
	SendAsyncResponse({
		{ "isOk", true },
		{ "hSteamLeaderboard", std::to_string(pCallback->m_hSteamLeaderboard) }
	}, asyncId);
}

void WrapperExtension::OnUploadLeaderboardScore(const std::string& hSteamLeaderboardStr, int32_t score, bool forceUpdate, double asyncId)
{
	if (pendingUploadLeaderboardScoreAsyncId != -1)
	{
		LogMessage("OnUploadLeaderboardScore(): another call is in progress so failing");
		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	pendingUploadLeaderboardScoreAsyncId = asyncId;

	// Note the steam leaderboard handle is parsed back to a uint64 from a string
	SteamLeaderboard_t hSteamLeaderboard = std::stoull(hSteamLeaderboardStr);
	ELeaderboardUploadScoreMethod method = (forceUpdate ? k_ELeaderboardUploadScoreMethodForceUpdate : k_ELeaderboardUploadScoreMethodKeepBest);

	SteamAPICall_t hSteamApiCall = SteamUserStats()->UploadLeaderboardScore(hSteamLeaderboard, method, score, nullptr, 0);
	uploadLeaderboardScoreCallResult.Set(hSteamApiCall, this, &WrapperExtension::OnUploadLeaderboardScoreResult);
}

void WrapperExtension::OnUploadLeaderboardScoreResult(LeaderboardScoreUploaded_t* pCallback, bool bIOFailure)
{
	// Use the asyncId from the call to OnUploadLeaderboardScore().
	double asyncId = pendingUploadLeaderboardScoreAsyncId;
	pendingUploadLeaderboardScoreAsyncId = -1;

	// If the asyncId is -1, then we weren't expecting this callback. Just log a message and bail out.
	if (asyncId == -1)
	{
		LogMessage("OnUploadLeaderboardScore() callback ignored due to no async id");
		return;
	}

	if (bIOFailure || !pCallback->m_bSuccess)
	{
		LogMessage("OnUploadLeaderboardScore() failed");

		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	SendAsyncResponse({
		{ "isOk", true },
		{ "hSteamLeaderboard", std::to_string(pCallback->m_hSteamLeaderboard) },
		{ "score", static_cast<double>(pCallback->m_nScore) },
		{ "didScoreChange", static_cast<bool>(pCallback->m_bScoreChanged) },
		{ "globalRankNew", static_cast<double>(pCallback->m_nGlobalRankNew) },
		{ "globalRankPrevious", static_cast<double>(pCallback->m_nGlobalRankPrevious) }
	}, asyncId);
}

void WrapperExtension::OnDownloadLeaderboardEntries(const std::string& hSteamLeaderboardStr, const std::string& dataRequestStr, int start, int end, double asyncId)
{
	if (pendingDownloadLeaderboardEntriesAsyncId != -1)
	{
		LogMessage("OnDownloadLeaderboardEntries(): another call is in progress so failing");
		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	pendingDownloadLeaderboardEntriesAsyncId = asyncId;

	SteamLeaderboard_t hSteamLeaderboard = std::stoull(hSteamLeaderboardStr);
	ELeaderboardDataRequest dataRequest;
	if (dataRequestStr == "global")
		dataRequest = k_ELeaderboardDataRequestGlobal;
	else if (dataRequestStr == "global-around-user")
		dataRequest = k_ELeaderboardDataRequestGlobalAroundUser;
	else if (dataRequestStr == "friends")
		dataRequest = k_ELeaderboardDataRequestFriends;
	else
		return;		// bad data request type - shouldn't happen, JS side validates

	SteamAPICall_t hSteamApiCall = SteamUserStats()->DownloadLeaderboardEntries(hSteamLeaderboard, dataRequest, start, end);
	downloadLeaderboardEntriesCallResult.Set(hSteamApiCall, this, &WrapperExtension::OnDownloadLeaderboardEntriesResult);
}

void WrapperExtension::OnDownloadLeaderboardEntriesResult(LeaderboardScoresDownloaded_t* pCallback, bool bIOFailure)
{
	// Use the asyncId from the call to OnDownloadLeaderboardEntries().
	double asyncId = pendingDownloadLeaderboardEntriesAsyncId;
	pendingDownloadLeaderboardEntriesAsyncId = -1;

	// If the asyncId is -1, then we weren't expecting this callback. Just log a message and bail out.
	if (asyncId == -1)
	{
		LogMessage("OnDownloadLeaderboardEntries() callback ignored due to no async id");
		return;
	}

	if (bIOFailure)
	{
		LogMessage("OnDownloadLeaderboardEntries() failed");

		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
		return;
	}

	SendAsyncResponse({
		{ "isOk", true },
		{ "hSteamLeaderboard", std::to_string(pCallback->m_hSteamLeaderboard) },
		{ "hSteamLeaderboardEntries", std::to_string(pCallback->m_hSteamLeaderboardEntries)},
		{ "entryCount", static_cast<double>(pCallback->m_cEntryCount) }
	}, asyncId);
}

void WrapperExtension::OnGetLeaderboardEntry(const std::string& hSteamLeaderboardEntriesStr, int index, double asyncId)
{
	// This message returns a single entry. The JavaScript side requests each entry individually, as it is easier
	// to manage async code on the JavaScript side.
	SteamLeaderboardEntries_t hSteamLeaderboardEntries = std::stoull(hSteamLeaderboardEntriesStr);
	LeaderboardEntry_t entry;
	bool isOk = SteamUserStats()->GetDownloadedLeaderboardEntry(hSteamLeaderboardEntries, index, &entry, nullptr, 0);

	if (isOk)
	{
		SendAsyncResponse({
			{ "isOk", true },
			{ "personaName", SteamFriends()->GetFriendPersonaName(entry.m_steamIDUser) },
			{ "globalRank", static_cast<double>(entry.m_nGlobalRank) },
			{ "score", static_cast<double>(entry.m_nScore) }
		}, asyncId);
	}
	else
	{
		SendAsyncResponse({
			{ "isOk", false }
		}, asyncId);
	}
}

void WrapperExtension::OnSetRichPresence(const std::string& key, const std::string& value)
{
	// Note the value may be an empty string to remove the key. Returns a boolean which is true if successful.
	bool result = SteamFriends()->SetRichPresence(key.c_str(), value.c_str());

	// If failed just log a diagnostic
	if (!result)
		LogMessage("SetRichPresence() failed");
}

void WrapperExtension::OnClearRichPresence()
{
	SteamFriends()->ClearRichPresence();
}

void WrapperExtension::OnTriggerScreenshot()
{
	SteamScreenshots()->TriggerScreenshot();
}

void WrapperExtension::OnScreenshotRequested()
{
	// Construct runtime will take screenshot and send data back via the "screenshot-data"
	// message, which is handled by OnScreenshotData().
	SendWebMessage("screenshot-requested", {});
}

void WrapperExtension::OnScreenshotData(const std::string& base64data, int width, int height)
{
	// Decode the base64 screenshot data and then call WriteScreenshot() to write this data as
	// a screenshot in Steam
	std::string decodedData = base64_decode(base64data);

	SteamScreenshots()->WriteScreenshot(const_cast<char*>(decodedData.data()), static_cast<uint32>(decodedData.size()), width, height);
}