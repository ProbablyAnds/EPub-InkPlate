#include "controllers/catalog_controller.hpp"
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "controllers/app_controller.hpp"
#include "controllers/device_pages.hpp"
#include "controllers/native_catalog_target.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/web_server.hpp"
#include "helpers/reader_selftest.hpp"
#include "models/card_writer.hpp"
#include "models/card_storage.hpp"
#include "models/page_locs.hpp"
#include "reader_paths.hpp"
#include "viewers/reader_shell.hpp"
#include "viewers/msg_viewer.hpp"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <algorithm>
#include <cstring>

namespace {
void wipe(std::string &s) {
  std::fill(s.begin(), s.end(), 0);
  s.clear();
}
} // namespace
void CatalogController::scan() {
  if (!stopTunnel())
    return message(stoppingNotice, View::HOME);
  rowPage = 0;
  view = View::NETWORKS;
  auto error =
      run("Scanning for compatible Wi-Fi", [&](Opds::Transfer &, const Opds::Cancel &c) -> const char * {
        return wifi.scan(networks, c) ? nullptr : c() ? "Scan cancelled." : "Wi-Fi scan failed.";
      }, false);
  if (error)
    return message(error, View::NETWORKS, Action::Scan);
  draw();
}
void CatalogController::edit(Field f) {
  editorBack = view;
  field = f;
  view = View::EDIT;
  switch (f) {
  case Field::SSID:
    keyboard.begin("Network name", ssid, 32);
    break;
  case Field::Password:
    keyboard.begin("Wi-Fi password", pass, 63, true);
    break;
  case Field::Name:
    keyboard.begin("Catalog display name", draft.label, 56);
    break;
  case Field::Address:
    keyboard.begin("Private HTTPS OPDS URL", draft.url.empty() ? "https://" : draft.url, Opds::MAX_URL, true);
    break;
  case Field::Search:
    keyboard.begin("Search catalog", query, 96);
    break;
  case Field::Gateway:
    keyboard.begin("Trusted local gateway", draft.gateway.empty() ? wifi.gateway() : draft.gateway, 15);
    break;
  }
}
void CatalogController::verify(bool save) {
  if (!save)
    draft = profile;
  else if (!stopTunnel())
    return message(stoppingNotice, View::PROFILE);
  if (draft.url.empty()) {
    entryView = view;
    return show(View::PROFILE);
  }
  if (draft.native && (!Catalog::overlayPeer(draft.peer) || Catalog::nativeHostname(draft.url, "").empty()))
    return message("Receive the private reader profile and catalog peer via USB.", View::PROFILE);
  if (Opds::resolve(draft.url, "").empty() || draft.label.empty())
    return message("Enter a name and valid private HTTPS URL.", View::PROFILE);
  auto base = draft.url;
  bool accessible = false;
  Opds::Feed result;
  demo = false;
  auto err =
      run("Verifying private catalog", [&](Opds::Transfer &get, const Opds::Cancel &cancel) -> const char * {
        if (auto error = Opds::fetchFeed(get, base, 0, result))
          return error;
        if (result.rows.empty())
          return nullptr;
        for (const auto &row : result.rows)
          if (!row.acquisition.empty()) {
            accessible = true;
            return nullptr;
          }
        for (const auto &row : result.rows)
          if (!row.navigation.empty()) {
            if (cancel())
              return "Catalog verification cancelled.";
            Opds::Feed library;
            if (auto error = Opds::fetchFeed(get, row.navigation, 0, library))
              return error;
            accessible = true;
            return nullptr;
          }
        return nullptr;
      });
  if (err) {
    verified = verifiedAccess = false;
    return message(err, save ? View::PROFILE : view, Action::Verify);
  }
  if (save) {
    if (!(draft.native ? Catalog::saveNative(draft) : Catalog::saveHome(draft)) ||
        !Catalog::selectNative(draft.native))
      return message("Verified, but the profile could not be saved.", View::PROFILE);
    profile = Catalog::selectedProfile();
  }
  sections.reset();
  quickSession = automaticDetail = false;
  verified = true;
  verifiedAccess = accessible;
  current = {base};
  history.clear();parentFeed={};parentCached=false;
  feed = std::move(result);
  show(View::VERIFY);
}
void CatalogController::browse(Location next, bool back, bool reconnect, bool quick) {
  automaticDetail = false;
  if (back && !history.empty() && next.url == history.back().url && next.offset == history.back().offset &&
      parentCached) {
    history.pop_back();
    current = std::move(next);
    feed = std::move(parentFeed);
    parentCached = false;
    return show(View::FEED);
  }
  if (back && !wifi.connected() && !reconnect) {
    retryLocation = std::move(next);
    retryBack = true;
    retryQuick = false;
    return message("Wi-Fi is off. Retry to load the parent page.", view, Action::Reload);
  }
  if (next.url.empty())
    return message("No compatible catalog link.", view);
  if (!back && view == View::FEED) {
    if (current.url == next.url && current.offset == next.offset)
      return message("Catalog navigation loop.", view);
    for (auto &loc : history)
      if (loc.url == next.url && loc.offset == next.offset)
        return message("Catalog navigation loop.", view);
    if (history.size() >= 12)
      return message("Navigation limit reached. Go back first.", view);
  }
  const auto requestedPage = next;
  Opds::Feed result;
  std::optional<Opds::Feed> rootSections;
  bool singleEdition = false;
  auto error = run("Opening bookshelf", [&](Opds::Transfer &get, const Opds::Cancel &cancel) -> const char * {
    std::vector<std::string> visited;
    for (;;) {
      if (cancel()) return "Catalog loading cancelled.";
      if (auto why = Opds::fetchFeed(get, next.url, next.offset, result)) return why;
      if (!quick || back || next.search || next.offset != 0 || visited.size() >= 6 || next.route.size() >= 13)
        return nullptr;
      visited.push_back(next.url);
      const bool atRoot = next.url == source() && next.route.empty();
      const auto action = Opds::quickLink(result, atRoot);
      if (action == Opds::Follow::None) return nullptr;
      if (action == Opds::Follow::OnlyEdition) {
        singleEdition = true;
        ReaderSelfTest::onlineUx("auto","sole-edition");
        return nullptr;
      }
      const bool all = action == Opds::Follow::Libraries;
      const auto &target = all ? result.librariesLink : result.rows.front().navigation;
      if (std::find(visited.begin(),visited.end(),target) != visited.end()) return nullptr;
      if (std::any_of(history.begin(),history.end(),[&](const Location &p) { return p.url == target; })) return nullptr;
      if (all) {
        Opds::Entry libraries;
        libraries.id = "allLibraries";
        next.route.insert(next.route.end(),result.librariesOffset / Opds::PAGE_SIZE,"L");
        next.route.push_back(CatalogQueue::folderStep(libraries));
      } else {
        next.route.push_back(CatalogQueue::folderStep(result.rows.front()));
      }
      next.url = target;
      next.offset = 0;
      if (all) rootSections = std::move(result);
      result = {};
      ReaderSelfTest::onlineUx("auto",all ? "catalog-libraries" : "sole-folder");
    }
  });
  if (rootSections) sections = std::move(rootSections);
  if (error) {
    retryLocation = requestedPage;
    retryBack = back;
    retryQuick = quick;
    return message(error, view, Action::Reload);
  }
  if (back) {
    if (!history.empty())
      history.pop_back();
    parentFeed = {};
    parentCached = false;
  } else if (view == View::FEED) {
    parentFeed = std::move(feed);
    parentCached = true;
    history.push_back(current);
  } else {
    history.clear();
    parentFeed = {};
    parentCached = false;
  }
  current = std::move(next);
  feed = std::move(result);
  verified = true;
  verifiedAccess = !feed.rows.empty();
  if (singleEdition) return openEntry(0, true);
  show(View::FEED);
}
void CatalogController::search() {
  if (query.empty())
    return show(View::FEED);
  auto url = Opds::searchUrl(current.url, searchPattern, query);
  if (url.empty())
    return message("This catalog search is unsupported.", View::FEED);
  auto route = current.route;
  auto previous = std::find(route.begin(), route.end(), "S");
  if (previous == route.end())
    route.push_back("S");
  else
    route.erase(previous + 1, route.end());
  browse({url, 0, std::move(route), true});
}
void CatalogController::download(bool checkEdition, bool refreshEntry) {
  CardWriter::Lease writer;
  if (!writer)
    return message("Card is busy. Retry.", view);
  auto &entry = feed.rows[selected];
  lastTitle = entry.title;
  const CatalogQueue::Item selectedBook{Opds::digestText(identity()), CatalogQueue::publicationId(identity(), entry),
                                        entry.title, current.route};
  bool duplicate = false;
  CatalogQueue::Item *queued = nullptr;
  if (!checkEdition) {
    auto error = queue.add(ReaderPaths::root(), selectedBook);
    if (error)
      return message(error, View::DETAIL);
    for (auto &q : queue.items)
      if (q.publication == selectedBook.publication) {
        queued = &q;
        break;
      }
    if (!queued)
      return message("Cannot reserve the transfer in the queue.", View::DETAIL);
    queued->state = CatalogQueue::State::Interrupted;
    if (!queue.save(ReaderPaths::root()))
      return message("Cannot checkpoint the transfer.", View::DETAIL);
  }
  auto error = run(checkEdition ? "Checking edition" : "Saving EPUB",
                   [&](Opds::Transfer &get, const Opds::Cancel &cancel) {
                     if (refreshEntry) {
                       if (auto err = CatalogQueue::resolve(get, cancel, source(), identity(), selectedBook, entry))
                         return err;
                     }
                     return Opds::importBook(
                         Catalog::storage(), get, identity(), entry, saved, cancel, {}, checkEdition,
                         &duplicate, true, [&] {
                           Catalog::phase(Catalog::Phase::Checking);
#if RR_HAS_MICROLINK
                           if (!demo && profile.native && ReaderPaths::fixtureProfile)
                             ReaderSelfTest::nativeResourceSample("validate");
#endif
                         }, &savedChecksum);
                   }, true, checkEdition ? Catalog::Phase::Checking : Catalog::Phase::RequestingBook);
  if (CardWriter::powerPaused())
    return message("Battery critically low. Transfer interrupted.", View::DETAIL);
  if (error && !checkEdition) {
    std::string sum;
    if (Opds::findPublication(Catalog::storage(), identity(), entry.id, saved, sum, &duplicate)) {
      savedChecksum = sum;
      error = nullptr;
    }
  }
  if (!stopNetwork())
    return message(stoppingNotice, view);
  wifi.useDemo(false);
  verified = verifiedAccess = false;
  if (error && queued) {
    queued->state = strstr(error, "cancel") || strstr(error, "interrupted") ? CatalogQueue::State::Interrupted
                                                                            : CatalogQueue::State::Failed;
    if (!queue.save(ReaderPaths::root()))
      return message("Cannot save transfer status. Retry from Transfers.", View::DETAIL);
  }
  if (error) {
    if (refreshEntry || !strcmp(error, "Catalog item is no longer available."))
      return message(error, View::DETAIL, checkEdition ? Action::RefreshCheck : Action::RefreshDownload);
    return message(error, View::DETAIL, checkEdition ? Action::Check : Action::Download);
  }
  duplicate |= existing && checkEdition && saved == sessionKey;
  lastIndexed = indexDownloaded(saved);
#if RR_HAS_MICROLINK
  if (!demo && profile.native && ReaderPaths::fixtureProfile)
    ReaderSelfTest::nativeResourceSample("index");
#endif
  if (queued) {
    queued->state = !lastIndexed ? CatalogQueue::State::IndexPending
                    : duplicate  ? CatalogQueue::State::Duplicate
                                 : CatalogQueue::State::Added;
    if (!queue.save(ReaderPaths::root()))
      return message("Book saved. Reconcile the receipt in Transfers.", View::DETAIL);
  }
  receiptText = lastIndexed ? (duplicate ? "Already in Library" : "Added to Library") : "Saved / index pending";
  show(View::SAVED);
}
void CatalogController::addQueue() {
  CardWriter::Lease writer;
  if (!writer)
    return message("Card is busy.", View::DETAIL);
  auto &e = feed.rows[selected];
  auto err =
      queue.add(ReaderPaths::root(), {Opds::digestText(identity()), CatalogQueue::publicationId(identity(), e),
                                      e.title, current.route});
  if (err)
    return message(err, View::DETAIL);
  queueBack = View::DETAIL;
  showQueueActions = false;
  rowPage = 0;
  show(View::QUEUE);
}
void CatalogController::resume(bool single) {
  CardWriter::Lease writer;
  if (!writer)
    return message("Card is busy. Retry.", View::QUEUE);
  if (!queue.load(ReaderPaths::root()))
    return message("Cannot read the saved queue.", View::QUEUE);
  for (size_t i = 0; i < queue.items.size(); ++i) {
    if (single && i != queueSelected)
      continue;
    auto &item = queue.items[i];
    if (CatalogQueue::complete(item.state))
      continue;
    auto storage = Catalog::storage();
    std::string filename, sum;
    bool duplicate = false;
    item.state = CatalogQueue::State::Interrupted;
    if (!queue.save(ReaderPaths::root()))
      return message("Cannot checkpoint the queue.", View::QUEUE);
    auto error =
        run("Receiving queued EPUB", [&](Opds::Transfer &get, const Opds::Cancel &cancel) -> const char * {
          if (Opds::findByIdentity(storage, item.publication, filename, sum, &duplicate, cancel))
            return nullptr;
          Opds::Entry entry;
          if (auto err = CatalogQueue::resolve(get, cancel, source(), identity(), item, entry))
            return err;
          return Opds::importBook(storage, get, identity(), entry, filename, cancel, {}, false, &duplicate,
                                  true, [] { Catalog::phase(Catalog::Phase::Checking); });
        }, true, Catalog::Phase::RequestingBook);
    if (CardWriter::powerPaused())
      return message("Battery critically low. Transfer interrupted.", View::QUEUE);
    if (error && Opds::findByIdentity(storage, item.publication, filename, sum, &duplicate))
      error = nullptr;
    item.state =
        error ? (strstr(error, "cancel") || strstr(error, "interrupted") ? CatalogQueue::State::Interrupted
                                                                         : CatalogQueue::State::Failed)
        : !indexDownloaded(filename) ? CatalogQueue::State::IndexPending
        : duplicate              ? CatalogQueue::State::Duplicate
                                 : CatalogQueue::State::Added;
    if (!queue.save(ReaderPaths::root()))
      return message("Cannot save queue progress. Check the receipt on retry.", View::QUEUE);
    if (error || item.state == CatalogQueue::State::IndexPending) {
      if (!stopNetwork())
        return message(stoppingNotice, View::QUEUE);
      return message(error ? error : "Saved. Retry the Library index.", View::QUEUE,
                     single ? Action::StartOne : Action::Resume);
    }
  }
  if (!stopNetwork())
    return message(stoppingNotice, view);
  wifi.useDemo(false);
  verified = verifiedAccess = false;
  showQueueActions = false;
  show(View::QUEUE);
}
void CatalogController::back() {
  switch (view) {
  case View::MESSAGE:
  case View::CONFIRM:
    return show(returnTo);
  case View::SETTINGS:
    fromSettings = false;
    ReaderShell::allSettings();
    return;
  case View::NETWORKS:
  case View::CONNECTION:
    return show(sourceView);
  case View::JOIN:
    wipe(pass);
    return show(View::NETWORKS);
  case View::PROFILE:
    draft = profile;
    return show(entryView);
  case View::VERIFY:
    return show(entryView == View::SETTINGS ? View::SETTINGS : View::HOME);
  case View::PRIVATE:
    return show(privateBack);
  case View::DETAIL:
    if (automaticDetail) {
      automaticDetail = false;
      if (!history.empty()) return browse(history.back(),true);
      if (sections) return press(Action::Sections);
    }
  case View::SAVED:
    return show(View::FEED);
  case View::QUEUE:
    if (showQueueActions) {
      showQueueActions = false;
      return show(View::QUEUE);
    }
    return show(queueBack);
  case View::RECEIVE:
    return show(sourceView);
  case View::UPLOAD:
    return confirm(Action::EndServer, "End the upload session?");
  case View::FEED:
    if (!history.empty())
      return browse(history.back(), true);
    if (quickSession) return appController.setController(AppController::Ctrl::DIR);
    return show(View::HOME);
  default:
    return show(View::HOME);
  }
}
void CatalogController::press(Action a, int i) {
  switch (a) {
  case Action::Back:
    return back();
  case Action::Retry: {
    auto retry = retryAction;
    view = returnTo;
    return press(retry);
  }
  case Action::Reload:
    return browse(retryLocation, retryBack, true, retryQuick);
  case Action::SetClock:
    retainForClock = true;
    devicePages.openClockFromCatalog();
    return;
  case Action::Wifi:
    sourceView = view == View::MESSAGE ? returnTo : view == View::CONNECTION ? sourceView : view;
    return wifi.connected() && view != View::SETTINGS ? show(View::CONNECTION) : scan();
  case Action::Scan:
    return scan();
  case Action::Network:
  case Action::Hidden:
    ssid = a == Action::Network ? networks.at(i).name : "";
    wipe(pass);
    remember = false;
    show(View::JOIN);
    if (a == Action::Hidden)
      edit(Field::SSID);
    return;
  case Action::SSID:
    return edit(Field::SSID);
  case Action::Password:
    return edit(Field::Password);
  case Action::Remember:
    remember = !remember;
    return draw();
  case Action::Join: {
    if (!stopTunnel())
      return message(stoppingNotice, View::JOIN);
    bool useSaved = !ssid.empty() && ssid == wifi.savedName() && pass.empty();
    if (ssid.empty() || (!useSaved && (pass.size() < 8 || pass.size() > 63)))
      return message("Use a network name and an 8 to 63 byte password.", View::JOIN);
    auto err = run("Joining Wi-Fi", [&](Opds::Transfer &, const Opds::Cancel &c) -> const char * {
      Catalog::phase(Catalog::Phase::Joining);
      if (useSaved ? wifi.joinSaved(ssid, c) : wifi.join(ssid, pass, remember, c))
        return nullptr;
      auto stage = std::string_view(wifi.lastJoinStage());
      if (c())
        return "Join cancelled.";
      if (stage == "wifi_auth")
        return "Wi-Fi authentication failed. Check the password.";
      if (stage == "wifi_dhcp")
        return "No DHCP address received.";
      if (stage == "wifi_save")
        return "Could not save the selected network.";
      return "Wi-Fi association failed. Check signal and network.";
    }, false);
    if (err)
      return message(err, View::JOIN, Action::Join);
    wipe(pass);
    return show(View::CONNECTION);
  }
  case Action::Connect:
    sourceView = view;
    return show(View::CONNECTION);
  case Action::Disconnect:
    return confirm(a, "Disconnect Wi-Fi?");
  case Action::FinishDisconnect:
    if (!stopTunnel())
      return message(stoppingNotice, View::HOME);
    return finishDisconnect();
  case Action::Profile:
    if (view == View::MESSAGE) {
      entryView = returnTo;
      if (returnTo == View::DETAIL && selected < feed.rows.size()) {
        auto &item = feed.rows[selected];
        repairItem = {Opds::digestText(identity()), CatalogQueue::publicationId(identity(), item), item.title,
                      current.route};
      }
      if (returnTo != View::PROFILE)
        draft = profile;
    } else if (view != View::PRIVATE || privateBack != View::PROFILE) {
      entryView = view == View::PRIVATE ? privateBack : view;
      draft = profile;
      repairItem = {};
    }
    if (entryView == View::PROFILE)
      entryView = View::HOME;
    demo = false;
    return show(View::PROFILE);
  case Action::EditName:
    return edit(Field::Name);
  case Action::EditAddress:
    return edit(Field::Address);
  case Action::USB: {
    ReaderBusy::Modal work(ReaderBusy::Action::Network);
    MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Receive via USB",
                    "Send the private catalog profile from your trusted computer over USB.");
    eventMgr.setStayOn(true);
    auto err = Catalog::receiveHomeProfile(draft);
    eventMgr.setStayOn(false);
    if (err)
      return message(err, View::PROFILE);
    return message("Draft received. Test and save on this reader.", View::PROFILE);
  }
  case Action::Roots:
    if (!draft.ca.empty())
      return confirm(a, "Use built-in certificate roots for this draft?");
    return message("Built-in roots selected. Receive a private CA via USB.", View::PROFILE);
  case Action::Verify:
    return verify(view == View::PROFILE);
  case Action::Browse:
    if (view == View::VERIFY) {
      if (!repairItem.publication.empty()) {
        Opds::Entry restored;
        auto err = run("Finding repaired catalog item", [&](Opds::Transfer &get, const Opds::Cancel &cancel) {
          return CatalogQueue::resolve(get, cancel, source(), identity(), repairItem, restored);
        });
        if (err)
          return message(err, View::VERIFY, Action::Browse);
        history.push_back(current);
        current = {source(), 0, repairItem.route};
        feed = {};
        feed.rows.push_back(std::move(restored));
        repairItem = {};
        return press(Action::Book, 0);
      }
      return show(View::FEED);
    }
    if (!demo && profile.url.empty()) {
      entryView = view;
      draft = profile;
      return show(View::PROFILE);
    }
    if (view == View::HOME && !demo) {
      if (quickSession && !current.url.empty()) return show(View::FEED);
      quickSession = true;
      return browse({source()},false,false,true);
    }
    return browse({source()});
  case Action::Options:
    queue.load(ReaderPaths::root());
    return show(View::HOME);
  case Action::Sections:
    if (!sections) return show(View::HOME);
    parentFeed = {};
    history.clear();
    parentCached = automaticDetail = false;
    current = {source()};
    feed = *sections;
    return show(View::FEED);
  case Action::Private:
    privateBack = view;
    if (view != View::PROFILE)
      draft = profile;
    return show(View::PRIVATE);
  case Action::Direct:
    if (draft.native) {
      if (!stopTunnel())
        return message(stoppingNotice, View::PRIVATE);
      draft = Catalog::homeProfile();
    }
    draft.gateway.clear();
    if (privateBack != View::PROFILE)
      entryView = privateBack;
    return show(View::PROFILE);
  case Action::Gateway:
    if (draft.native) {
      if (!stopTunnel())
        return message(stoppingNotice, View::PRIVATE);
      draft = Catalog::homeProfile();
    }
    return edit(Field::Gateway);
  case Action::TestGateway: {
    if (!stopTunnel())
      return message(stoppingNotice, View::PRIVATE);
    bool service = false;
    auto err =
        run("Testing private route", [&](Opds::Transfer &get, const Opds::Cancel &cancel) -> const char * {
          if (!wifi.startSta(cancel))
            return "Connect to the selected Wi-Fi first.";
          if (wifi.gateway() != draft.gateway)
            return "Selected gateway is unavailable on this network.";
          if (draft.url.empty())
            return nullptr;
          Opds::Feed check;
          auto error = Opds::fetchFeed(get, draft.url, 0, check);
          service = !error;
          return error;
        });
    if (err)
      return message(err, View::PRIVATE, Action::TestGateway);
    return message(!service                 ? "Current DHCP gateway matches. Service untested."
                   : Catalog::usedGateway() ? "Private catalog reached via the selected gateway."
                                            : "Catalog reached directly on this Wi-Fi.",
                   View::PRIVATE);
  }
  case Action::Native:
#if RR_HAS_MICROLINK
    if (ReaderPaths::fixtureProfile || Catalog::nativeQualified()) {
      if (!stopTunnel())
        return message(stoppingNotice, View::PRIVATE);
      if (!draft.native)
        draft = Catalog::nativeProfile();
      if (privateBack != View::PROFILE)
        entryView = privateBack;
      return show(View::PROFILE);
    }
#endif
    return message("Native Tailscale is awaiting device qualification.", View::PRIVATE);
  case Action::Handoff:
  case Action::Receive:
    sourceView = view;
    ap = false;
    return show(View::RECEIVE);
  case Action::Lan:
  case Action::Ap:
    ap = a == Action::Ap;
    return draw();
  case Action::StartServer: {
    if (!stopTunnel())
      return message(stoppingNotice, View::RECEIVE);
    auto s = Catalog::storage();
    if (s.available() <= Opds::CARD_RESERVE)
      return message("Card unavailable or insufficient free space.", View::RECEIVE);
    if (!bookController.checkpoint())
      return message("Reading position could not be saved.", View::RECEIVE);
    bookController.leave(true);
    pageLocs.stopControlTask();
    auto err = run("Starting local intake", [&](Opds::Transfer &, const Opds::Cancel &cancel) -> const char * {
      Catalog::phase(Catalog::Phase::Joining);
      if (ap && !stopNetwork())
        return stoppingNotice;
      bool joined = ap ? wifi.startAp() : wifi.startSta(cancel);
      if (cancel()) {
        return stopNetwork() ? "Cancelled." : stoppingNotice;
      }
      return joined ? nullptr : "Cannot start local Wi-Fi.";
    }, false);
    if (err)
      return message(err, View::RECEIVE, Action::StartServer);
    // Start the intake worker after releasing the radio setup worker's stack.
    if (!startWebServerHeadless(ap ? WebServerMode::AP : WebServerMode::STA)) {
      if (!stopNetwork())
        return message(stoppingNotice, View::RECEIVE);
      return message("Cannot start the local upload session.", View::RECEIVE, Action::StartServer);
    }
    eventMgr.setStayOn(true);
    sessionKey.clear();
    return show(View::UPLOAD);
  }
  case Action::EndServer:
    return confirm(a, "End the upload session?");
  case Action::Extend:
    if (!UploadSession::extend())
      return pollSession();
    return draw();
  case Action::Queue:
    if (!queue.load(ReaderPaths::root()))
      return message("Cannot read the saved queue.", view);
    queueBack = view;
    showQueueActions = false;
    rowPage = 0;
    return show(View::QUEUE);
  case Action::QueueItem:
    queueSelected = i;
    showQueueActions = true;
    return draw();
  case Action::AddQueue:
    return addQueue();
  case Action::Resume:
  case Action::StartOne:
    return resume(a == Action::StartOne);
  case Action::Remove:
    return confirm(a, "Remove this entry from the queue?");
  case Action::ClearPending:
    return confirm(a, "Cancel all remaining transfers?");
  case Action::Book: {
    selected = i;
    auto &e = feed.rows.at(i);
    if (e.acquisition.empty() && !e.navigation.empty()) {
      auto route = current.route;
      route.push_back(CatalogQueue::folderStep(e));
      return browse({e.navigation, 0, std::move(route), current.search}, false, false, quickSession);
    }
    return openEntry(i);
  }
  case Action::Next: {
    auto route = current.route;
    route.push_back(feed.more ? "L" : "N");
    if (feed.more)
      return browse({current.url, current.offset + Opds::PAGE_SIZE, std::move(route), current.search});
    if (!feed.next.empty())
      return browse({feed.next, 0, std::move(route), current.search});
    return;
  }
  case Action::Previous:
    if (!history.empty())
      return browse(history.back(), true);
    if (!feed.previous.empty()) {
      auto route = current.route;
      route.push_back("P");
      return browse({feed.previous, 0, std::move(route), current.search}, true);
    }
    return back();
  case Action::Search: {
    if (!current.search) {
      auto error = run("Checking catalog search", [&](Opds::Transfer &get, const Opds::Cancel &) {
        return Opds::advertisedSearch(get, feed, searchPattern);
      });
      if (error)
        return message(error, view);
    }
    return edit(Field::Search);
  }
  case Action::ClearSearch:
    query.clear();
    if (!history.empty() && history.back().search)
      parentCached = false;
    while (!history.empty() && history.back().search)
      history.pop_back();
    return history.empty() ? browse({source()}) : browse(history.back(), true);
  case Action::Download:
    return download();
  case Action::RefreshDownload:
  case Action::RefreshCheck:
    return download(a == Action::RefreshCheck, true);
  case Action::Check:
    if (view == View::SAVED) {
      CardWriter::Lease writer;
      if (!writer)
        return message("Card is busy.", view);
      ReaderBusy::Scope work(ReaderBusy::Action::Index);
      if (savedChecksum.empty() || Opds::fileDigest(Catalog::storage().books + "/" + saved) != savedChecksum)
        return message("Local edition changed. Check the card.", view);
      lastIndexed = indexDownloaded(saved);
      receiptText = lastIndexed ? "Available in Library" : "Saved / index pending";
      return draw();
    }
    return download(true);
  case Action::Open: {
    ReaderBusy::Scope work(ReaderBusy::Action::Opening);
    if (!savedChecksum.empty() && Opds::fileDigest(Catalog::storage().books + "/" + saved) != savedChecksum)
      return message("Local edition changed. Check the card and refresh the Library.", view);
    if (!saved.empty() && booksDirController.openShelfBook(saved.c_str()))
      return;
    return message("Cannot open this local book.", view);
  }
  case Action::Library:
    if (view == View::SAVED && !saved.empty())
      booksDirController.focusShelfBook(saved.c_str());
    appController.setController(AppController::Ctrl::DIR);
    return;
  case Action::Continue:
    return current.url.empty() ? press(Action::Browse) : show(View::FEED);
  case Action::ForgetWifi:
    return confirm(a, "Forget the saved Wi-Fi station and password?");
  case Action::ForgetCatalog:
    return confirm(a, "Forget the private catalog address and certificate?");
  case Action::Confirm:
    switch (confirmation) {
    case Action::EndServer: {
      ReaderBusy::Scope work(ReaderBusy::Action::StopUpload);
      if (!stopTunnel())
        return message(stoppingNotice, View::RECEIVE);
      stopWebServer();
      eventMgr.setStayOn(false);
      return show(View::RECEIVE);
    }
    case Action::Disconnect:
      if (!stopNetwork())
        return message(stoppingNotice, returnTo);
      verified = verifiedAccess = false;
      return show(returnTo);
    case Action::ForgetWifi:
      if (!stopNetwork())
        return message(stoppingNotice, View::SETTINGS);
      if (!wifi.forgetStation())
        return message("Could not forget the saved network.", View::SETTINGS);
      verified = verifiedAccess = false;
      return show(View::SETTINGS);
    case Action::ForgetCatalog:
      if (!stopNetwork())
        return message(stoppingNotice, View::SETTINGS);
      if (!(profile.native ? Catalog::saveNative({}) : Catalog::saveHome({})) ||
          (profile.native && !Catalog::selectNative(false)))
        return message("Could not forget the catalog.", View::SETTINGS);
      profile = Catalog::selectedProfile();
      draft = profile;
      verified = verifiedAccess = false;
      history.clear();
      sections.reset();
      quickSession = automaticDetail = false;
      feed = {};
      current = {};
      return show(View::SETTINGS);
    case Action::Roots:
      draft.ca.clear();
      return show(View::PROFILE);
    case Action::Remove:
    case Action::ClearPending: {
      CardWriter::Lease writer;
      if (!writer || !queue.load(ReaderPaths::root()))
        return message("Cannot update saved queue.", View::QUEUE);
      if (confirmation == Action::Remove && queueSelected < queue.items.size())
        queue.items.erase(queue.items.begin() + queueSelected);
      if (confirmation == Action::ClearPending)
        std::erase_if(queue.items, [](auto &q) { return !CatalogQueue::complete(q.state); });
      if (!queue.save(ReaderPaths::root())) {
        queue.load(ReaderPaths::root());
        return message("Cannot save queue changes.", View::QUEUE);
      }
      rowPage = 0;
      showQueueActions = false;
      return show(View::QUEUE);
    }
    default:
      return back();
    }
  case Action::Fixture:
    if (!demoUrl.empty()) {
      sections.reset();
      parentFeed = {};
      parentCached = quickSession = automaticDetail = false;
      history.clear();
      current = {};
      demo = true;
      return browse({demoUrl});
    }
    return;
  case Action::MoreRows:
    rowPage = (rowPage + 1) % (((view == View::QUEUE ? queue.items.size() : networks.size()) + 4) / 5);
    return draw();
  }
}
void CatalogController::inputEvent(const EventMgr::Event &e) {
  // Complete any foreground CardWriter lease and persist its outcome before sleep.
  struct Finish {
    CatalogController &owner;
    ~Finish() { owner.finishPowerRequest(); }
  } finish{*this};
  if (view == View::EDIT) {
    auto result = keyboard.inputEvent(e);
    if (result == KeyboardViewer::Result::EDITING)
      return;
    std::string value = keyboard.text();
    keyboard.clear();
    view = editorBack;
    if (result == KeyboardViewer::Result::CANCELLED)
      return draw();
    switch (field) {
    case Field::SSID:
      ssid = std::move(value);
      break;
    case Field::Password:
      pass = std::move(value);
      break;
    case Field::Name:
      if (value.empty())
        return message("Enter a catalog display name.", view);
      draft.label = value;
      break;
    case Field::Address: {
      auto url = Opds::resolve(value, "");
      if (url.empty())
        return message("Enter a valid HTTPS address.", view);
      if (Opds::resolve(draft.url, url).empty()) {
        draft.ca.clear();
        if (draft.native)
          draft.peer.clear();
      }
      draft.url = std::move(url);
      break;
    }
    case Field::Gateway: {
      in_addr addr{};
      if (inet_pton(AF_INET, value.c_str(), &addr) != 1 || !addr.s_addr)
        return message("Enter a valid local gateway IPv4 address.", view);
      draft.gateway = std::move(value);
      if (privateBack != View::PROFILE)
        entryView = privateBack;
      return show(View::PROFILE);
    }
    case Field::Search:
      query = std::move(value);
      return search();
    }
    return draw();
  }
  if (e.kind != EventMgr::EventKind::TAP)
    return;
  if (view == View::HOME && ReaderShell::tapMainNav(e, ReaderShell::Tab::Online))
    return;
  int x = ReaderShell::designX(e.x), y = ReaderShell::designY(e.y);
  for (auto h : hits)
    if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) {
      const char *action = h.action == Action::Book ? (feed.shelf == Opds::Shelf::Libraries ? "library" :
        feed.shelf == Opds::Shelf::Series ? "edition" : "book") :
        h.action == Action::Back ? "back" : h.action == Action::Download ? "download" :
        h.action == Action::Next || h.action == Action::Previous ? "page" :
        h.action == Action::Options ? "options" : h.action == Action::Sections ? "catalog-sections" :
        h.action == Action::Retry ? "retry" : nullptr;
      if (action) ReaderSelfTest::onlineUx("tap",action);
      press(h.action, h.item);
      return;
    }
}
bool CatalogController::tapFixture(Action a, int item) {
  if (!ReaderPaths::fixtureProfile)
    return false;
  for (auto h : hits)
    if (h.action == a && h.item == item) {
      appController.inputEvent({EventMgr::EventKind::TAP, uint16_t(ReaderShell::x(h.x + h.w / 2)),
                                uint16_t(ReaderShell::y(h.y + h.h / 2)), 0});
      return true;
    }
  return false;
}
const char *CatalogController::selectFixtureTitle(const std::string &url, const std::string &pem, const char *uiUrl) {
  if (uiUrl) {
    if (!ReaderPaths::fixtureProfile || appController.current()!=AppController::Ctrl::DIR ||
        !booksDirController.showingShelf() || Opds::resolve(url,uiUrl)!=uiUrl || !Catalog::validCa(pem))
      return "network.ui_profile";
    Catalog::Profile temporary;
    temporary.url=uiUrl;
    temporary.ca=pem;
    temporary.label="Fixture bookshelf";
    if (!Catalog::saveHome(temporary) || !Catalog::selectNative(false)) return "network.ui_profile";
    ReaderSelfTest::catalogStage("profile-validated");
    appController.inputEvent({EventMgr::EventKind::TAP,uint16_t(ReaderShell::x(284)),uint16_t(ReaderShell::y(975)),0});
    appController.finishTransitions();
    if (appController.current()!=AppController::Ctrl::CATALOG || view!=View::FEED || feed.shelf!=Opds::Shelf::Libraries)
      return Catalog::diagnostic("network.ui_root",notice.c_str());
    auto choose=[&](const char *title) {
      int at=-1;
      for (size_t n=0;n<feed.rows.size();++n) if (feed.rows[n].title==title) {
        if (at>=0) return false;
        at=static_cast<int>(n);
      }
      return at>=0 && tapFixture(Action::Book,at);
    };
    ReaderSelfTest::catalogStage("root-feed");
    if (feed.rows.size()!=2 || !choose("Other library") || view!=View::MESSAGE || !tapFixture(Action::Retry) ||
        view!=View::FEED || !feed.rows.empty() || !tapFixture(Action::Back) || feed.shelf!=Opds::Shelf::Libraries ||
        feed.rows.size()!=2 || !choose("Pond stories") || view!=View::FEED || feed.rows.size()!=2)
      return Catalog::diagnostic("network.ui_shelf",notice.c_str());
    ReaderSelfTest::catalogStage("collection-feed");
    if (!choose("Lantern Pond") || view!=View::FEED || feed.rows.size()!=2 ||
        !tapFixture(Action::Back) || view!=View::FEED || feed.rows.size()!=2 || !choose("Lantern Pond") ||
        view!=View::FEED || feed.rows.size()!=2 || !choose("Illustrated edition") || view!=View::DETAIL ||
        feed.rows[selected].author!="Willow Pike" || feed.rows[selected].id!="urn:ribbit:lan:b") return "network.ui_title";
    ReaderSelfTest::catalogStage("publication");
    return nullptr;
  }
  if (!ReaderPaths::fixtureProfile || !setDemo(url, pem) || appController.current() != AppController::Ctrl::DIR)
    return "network.ui_profile";
  if (!booksDirController.showingShelf())
    return "network.ui_shelf_entry";
  ReaderSelfTest::catalogStage("profile-validated");
  appController.inputEvent(
      {EventMgr::EventKind::TAP, uint16_t(ReaderShell::x(284)), uint16_t(ReaderShell::y(975)), 0});
  appController.finishTransitions();
  if (appController.current() != AppController::Ctrl::CATALOG)
    return "network.ui_online_tab";
  if (view != View::HOME)
    return "network.ui_online_home";
  ReaderSelfTest::catalogStage("online-home");
  if (!tapFixture(Action::Fixture) || view != View::FEED)
    return Catalog::diagnostic("network.ui_root", notice.c_str());
  ReaderSelfTest::catalogStage("root-feed");
  if (feed.rows.size() != 1 || !tapFixture(Action::Book) || view != View::FEED || feed.rows.size() != 2)
    return Catalog::diagnostic("network.ui_shelf", notice.c_str());
  ReaderSelfTest::catalogStage("collection-feed");
  if (!tapFixture(Action::Book, 1) || view != View::DETAIL || feed.rows[selected].author != "Willow Pike")
    return "network.ui_title";
  ReaderSelfTest::catalogStage("publication");
  return nullptr;
}
const char *CatalogController::saveFixtureTitle(std::string &basename) {
  if (!ReaderPaths::fixtureProfile || view != View::DETAIL || !tapFixture(Action::Download))
    return "network.ui_download_button";
  if (view != View::SAVED || !lastIndexed || saved.empty())
    return Catalog::diagnostic("network.ui_download", notice.c_str());
  basename = saved;
  if (!tapFixture(Action::Library))
    return "network.ui_receipt_library";
  appController.finishTransitions();
  if (appController.current() != AppController::Ctrl::DIR || !booksDirController.showingShelf())
    return "network.ui_library_return";
  return nullptr;
}

const char *CatalogController::selectNativeFixtureTitle(bool relayOnly) {
#if RR_HAS_MICROLINK
  if (!ReaderPaths::fixtureProfile || appController.current() != AppController::Ctrl::DIR ||
      !booksDirController.showingShelf())
    return "native.ui_entry";
  if (Catalog::nativeProfile().url.empty())
    return "native.ui_profile";
  if (!Catalog::selectedProfile().native && !Catalog::selectNative(true)) return "native.ui_profile";
  fixtureRelay=relayOnly;
  appController.inputEvent({EventMgr::EventKind::TAP,uint16_t(ReaderShell::x(284)),uint16_t(ReaderShell::y(975)),0});
  appController.finishTransitions();
  if (appController.current()!=AppController::Ctrl::CATALOG) return "native.ui_online";
  if (view!=View::FEED) return Catalog::diagnostic("native.ui_verify",notice.c_str());
  if (feed.shelf!=Opds::Shelf::Libraries || (feed.rows.size()<2 && !feed.more && feed.next.empty()))
    return "native.ui_browse";
  for (unsigned page=0;page<16 && view==View::FEED;++page) {
    const char *wanted=feed.shelf==Opds::Shelf::Libraries ? "RibbitReader Check" : "Test Book Title";
    int found=-1;
    for (size_t n=0;n<feed.rows.size();++n) if (feed.rows[n].title==wanted) {
      if (found>=0) return "native.ui_ambiguous";
      found=static_cast<int>(n);
    }
    if (found>=0) {
      if (!tapFixture(Action::Book,found)) return "native.ui_publication";
    } else if (feed.more || !feed.next.empty()) {
      if (!tapFixture(Action::Next)) return "native.ui_next";
    } else return "native.ui_missing";
    if (view==View::MESSAGE) return Catalog::diagnostic("native.ui_publication",notice.c_str());
  }
  if (view!=View::DETAIL || feed.rows[selected].acquisition.empty()) return "native.ui_missing";
  return nullptr;
#else
  return "native.unavailable";
#endif
}

const char *CatalogController::saveNativeFixtureTitle(std::string &name, bool &existingFile) {
  if (!ReaderPaths::fixtureProfile || !profile.native || view != View::DETAIL)
    return "native.ui_detail";
  existingFile = existing;
  if (existingFile) {
    name = sessionKey;
    return "native.ui_already_imported";
  }
  if (!tapFixture(Action::Download) || view != View::SAVED || !lastIndexed || saved.empty())
    return Catalog::diagnostic("native.ui_download", notice.c_str());
  name = saved;
  if (!tapFixture(Action::Library))
    return "native.ui_receipt_library";
  appController.finishTransitions();
  return appController.current() == AppController::Ctrl::DIR && booksDirController.showingShelf() ?
      nullptr : "native.ui_library_return";
}
#endif
