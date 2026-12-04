#pragma once
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "controllers/catalog_transport.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/catalog_profile.hpp"
#include "models/catalog_queue.hpp"
#include "controllers/wifi.hpp"
#include "helpers/reader_busy.hpp"
#include <optional>
#include "viewers/keyboard_viewer.hpp"

class CatalogController {
public:
  bool setDemo(const std::string &url, const std::string &pem, const std::string &station = {},
               const std::string &password = {});
  void restoreDemo();
  bool demoSleepProbe(bool beforeSleep);
  const char *settingsProbe(bool beforeSleep);
  const char *selectFixtureTitle(const std::string &url, const std::string &pem, const char *uiUrl = nullptr);
  const char *saveFixtureTitle(std::string &basename);
  void fixtureApproval(const char *url);
  const char *selectNativeFixtureTitle(bool relayOnly);
  const char *saveNativeFixtureTitle(std::string &name, bool &existingFile);
  void enter();
  void idle();
  void pollSession();
  void showNetworkSettings();
  void showWifi();
  void showQueue();
  void disconnectSession();
  bool isConnected() const;
  bool leave(bool sleep = false, AppController::Ctrl next = AppController::Ctrl::NONE);
  void inputEvent(const EventMgr::Event &);

private:
  enum class View {
    HOME,
    NETWORKS,
    JOIN,
    CONNECTION,
    PROFILE,
    VERIFY,
    FEED,
    DETAIL,
    QUEUE,
    SAVED,
    RECEIVE,
    UPLOAD,
    PRIVATE,
    SETTINGS,
    EDIT,
    CONFIRM,
    MESSAGE
  };
  enum class Field { SSID, Password, Name, Address, Search, Gateway };
  enum class Action {
    Back,
    Wifi,
    Scan,
    Network,
    Hidden,
    SSID,
    Password,
    Remember,
    Join,
    Connect,
    Disconnect,
    FinishDisconnect,
    Profile,
    EditName,
    EditAddress,
    USB,
    Roots,
    Verify,
    Browse,
    Options,
    Sections,
    Private,
    Gateway,
    TestGateway,
    Direct,
    Native,
    Handoff,
    Receive,
    Lan,
    Ap,
    StartServer,
    EndServer,
    Extend,
    Queue,
    QueueItem,
    AddQueue,
    Resume,
    Remove,
    ClearPending,
    StartOne,
    Book,
    Next,
    Previous,
    Search,
    ClearSearch,
    Download,
    RefreshDownload,
    RefreshCheck,
    Open,
    Library,
    Continue,
    ForgetWifi,
    ForgetCatalog,
    Confirm,
    Fixture,
    Check,
    MoreRows,
    Retry,
    Reload,
    SetClock
  };
  struct Hit {
    int x, y, w, h;
    Action action;
    int item;
  };
  struct Location {
    std::string url;
    size_t offset = 0;
    std::vector<std::string> route;
    bool search = false;
  };
  View view = View::HOME, returnTo = View::HOME, sourceView = View::HOME, entryView = View::HOME,
       requested = View::HOME, editorBack = View::HOME, queueBack = View::HOME, privateBack = View::HOME;
  Action confirmation = Action::Back, retryAction = Action::Back;
  Field field = Field::SSID;
  KeyboardViewer keyboard;
  Catalog::Profile profile, draft;
  bool fixtureRelay = false, quickSession = false, retryQuick = false, automaticDetail = false;
  int64_t retryStopAt = 0;
  AppController::Ctrl afterStop = AppController::Ctrl::NONE;
  static constexpr const char *stoppingNotice = "Private connection is still stopping.";
  void finishDisconnect();
  bool stopTunnel();
  bool stopNetwork();
  bool demo = false, remember = false, verified = false, verifiedAccess = false, ap = false, existing = false,
       fromSettings = false, showQueueActions = false, lastIndexed = false, retainForClock = false,
       retryBack = false, sleepAfterOperation = false;
  std::string demoUrl, demoCa, ssid, pass, notice, saved, query, searchPattern, lastTitle, receiptText,
      sessionKey, savedChecksum;
  std::vector<WIFI::Network> networks;
  std::vector<Hit> hits;
  Opds::Feed feed, parentFeed;
  std::optional<Opds::Feed> sections;
  bool parentCached = false;
  CatalogQueue::Journal queue;
  std::optional<ReaderBusy::Modal> progressBoundary;
  Location current{}, retryLocation{};
  CatalogQueue::Item repairItem{};
  std::vector<Location> history;
  size_t selected = 0, queueSelected = 0, rowPage = 0;
  const std::string &source() const;
  const std::string &identity() const;
  void show(View);
  void launch(View, bool settings = false);
  void draw();
  void finishPowerRequest();
  void back();
  void press(Action, int item = 0);
  bool tapFixture(Action, int item = 0);
  void scan();
  void edit(Field);
  void verify(bool save);
  void addQueue();
  void resume(bool single);
  void search();
  void confirm(Action, const std::string &);
  void message(const std::string &, View, Action retry = Action::Back);
  void browse(Location, bool back = false, bool reconnect = false, bool quick = false);
  void openEntry(size_t index, bool automatic = false);
  bool indexDownloaded(std::string &name);
  void download(bool checkEdition = false, bool refreshEntry = false);
  const char *run(const char *label,
                  const std::function<const char *(Opds::Transfer &, const Opds::Cancel &)> &operation,
                  bool usesCatalog = true, Catalog::Phase activity = Catalog::Phase::OpeningShelf);
};
extern CatalogController catalogController;
#endif
