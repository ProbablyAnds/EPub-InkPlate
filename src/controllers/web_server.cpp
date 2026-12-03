// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#include "global.hpp"

#if EPUB_INKPLATE_BUILD && !INKPLATE_6PLUS

  #include "config.hpp"
  #include "controllers/wifi.hpp"
  #include "models/page_locs.hpp"
  #include "viewers/msg_viewer.hpp"

  #include <fstream>
  #include <strings.h>
  #include <string_view>
  #include <sys/param.h>
  #include <sys/stat.h>
  #include <sys/unistd.h>

  extern "C" {
    #include <dirent.h>
  }

  #include "esp_err.h"

  #include "esp_http_server.h"
  #include "esp_vfs.h"
  #include "reader_paths.hpp"

  #include "config.hpp"

  #define __WEB_SERVER__ 1
  #include "web_server.hpp"

  static constexpr char const *TAG = "WebServer";

  static constexpr int32_t     FILE_PATH_MAX   = 256;
  static constexpr int32_t     MAX_FILE_SIZE   = 25 * 1024 * 1024;
  static constexpr int32_t     SCRATCH_BUFSIZE = 8192;

  #define MAX_FILE_SIZE_STR "25MB"

  static httpd_handle_t server = nullptr;

  struct FileServerData {
    char base_path[FILE_PATH_MAX];
    char scratch[SCRATCH_BUFSIZE];
  };

  static FileServerData *serverData = nullptr;

  // Redirects incoming GET request for /index.html

  static auto indexHtmlGetHandler(httpd_req_t *req) -> esp_err_t {
    httpd_resp_set_status(req, "307 Temporary Redirect");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0); // Response body can be empty
    return ESP_OK;
  }

  // Respond with an icon file embedded in flash.

  static auto faviconGetHandler(httpd_req_t *req) -> esp_err_t {
    extern const unsigned char favicon_ico_start[] asm ("_binary_favicon_ico_start");
    extern const unsigned char favicon_ico_end[] asm ("_binary_favicon_ico_end");
    const size_t               favicon_ico_size = (favicon_ico_end - favicon_ico_start);
    httpd_resp_set_type(req, "image/x-icon");
    httpd_resp_send(req, (const char *)favicon_ico_start, favicon_ico_size);
    return ESP_OK;
  }

  static bool epubFilename(std::string_view name) {
    return name.size() > 5 && strncasecmp(name.data() + name.size() - 5, ".epub", 5) == 0;
  }

  static std::string encodeName(std::string_view name) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : name) {
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
        result += static_cast<char>(c);
      } else {
        result += '%';
        result += hex[c >> 4];
        result += hex[c & 15];
      }
    }
    return result;
  }

  static std::string escapeText(std::string_view name) {
    std::string result;
    for (char c : name) {
      switch (c) {
      case '&': result += "&amp;"; break;
      case '<': result += "&lt;"; break;
      case '>': result += "&gt;"; break;
      default: result += c; break;
      }
    }
    return result;
  }

  /* Send HTTP response with a run-time generated html consisting of
   * a list of all files and folders under the requested path.
   * In case of SPIFFS this returns empty list when path is any
   * string other than '/', since SPIFFS doesn't support directories */
  static auto httpRespDirHtml(httpd_req_t *req, const char *dirpath) -> esp_err_t {
    char           entrysize[16];
    const char *   entrytype;

    struct dirent *entry;
    struct stat    entry_stat;

    LOG_D("Opening dir: {}.", dirpath);

    const size_t dirpath_len = strlen(dirpath);

    /* Retrieve the base path of file storage to construct the full path */
    std::string entrypath = dirpath;
    entrypath.resize(entrypath.size() - 1);
    DIR *dir = opendir(entrypath.c_str());
    entrypath.append("/");

    if (dir == nullptr) {
      LOG_E("Failed to stat dir : {} ({})", dirpath, strerror(errno));
      httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Directory does not exist");
      return ESP_FAIL;
    }

    httpd_resp_sendstr_chunk(
      req, "<!DOCTYPE html><html>"
      "<head>"
      "<meta charset=\"UTF-8\">"
      "<title>EPub-InkPlate Books Server</title>"
      "<style>"
      "table {font-family: Arial, Helvetica, sans-serif;}"
      "table.list {width: 100%;}"
      "table.list {border-collapse: collapse;}"
      "table.list td {border: 1px solid #ddd; padding: 8px;}"
      "table.list tr:nth-child(even){background-color: #f2f2f2;}"
      "table.list td:nth-child(1), table.list th:nth-child(1){text-align: left;}"
      "table.list td:nth-child(2), table.list th:nth-child(2){text-align: center;}"
      "table.list td:nth-child(3), table.list th:nth-child(3){text-align: right; }"
      "table.list td:nth-child(4), table.list th:nth-child(4){text-align: center;}"
      "table.list th {border: 1px solid #077C95; padding: 12px 8px; background-color: "
      "#077C95; color: white;}"
      "table.list tr:hover {background-color: #ddd;}"
      "</style>"
      "<script>"
      "function sortTable(n) {"
      "var table, rows, switching, i, x, y, shouldSwitch, dir;"
      "table = document.getElementById(\"sorted\");"
      "switching = true;"
      "dir = table.getAttribute(\"next_sort\");"
      "while (switching) {"
      "switching = false; rows = table.rows;"
      "for (i = 1; i < (rows.length - 1); ++i) {"
      "shouldSwitch = false;"
      "x = rows[i].getElementsByTagName(\"TD\")[n];"
      "y = rows[i + 1].getElementsByTagName(\"TD\")[n];"
      "if (dir == \"asc\") {"
      "if (x.innerHTML.toLowerCase() > y.innerHTML.toLowerCase()) {"
      "shouldSwitch= true; break;"
      "}"
      "} else if (dir == \"desc\") {"
      "if (x.innerHTML.toLowerCase() < y.innerHTML.toLowerCase()) {"
      "shouldSwitch = true; break;"
      "}"
      "}"
      "}"
      "if (shouldSwitch) {"
      "rows[i].parentNode.insertBefore(rows[i + 1], rows[i]);"
      "switching = true;"
      "}"
      "}"
      "table.setAttribute(\"next_sort\", (dir == \"asc\") ? \"desc\" : \"asc\");"
      "}"
      "</script>"
      "</head>"
      "<body>");

    extern const unsigned char upload_script_start[] asm ("_binary_upload_script_html_start");
    extern const unsigned char upload_script_end[] asm ("_binary_upload_script_html_end");
    const size_t               upload_script_size = (upload_script_end - upload_script_start);

    httpd_resp_send_chunk(req, (const char *)upload_script_start, upload_script_size);

    httpd_resp_sendstr_chunk(
      req, "<table class=\"fixed list\" id=\"sorted\" next_sort=\"asc\">"
      "<colgroup><col width=\"70%\"/><col width=\"8%\"/><col width=\"14%\"/><col "
      "width=\"8%\"/></colgroup>"
      "<thead><tr><th onclick=\"sortTable(0)\">Name</th><th>Type</th><th>Size "
      "(Bytes)</th><th>Delete</th></tr></thead>"
      "<tbody>");

    while ((entry = readdir(dir)) != NULL) {
      if (!epubFilename(entry->d_name) || entry->d_type == DT_DIR) continue;
      const std::string url = "/" + encodeName(entry->d_name);

      entrytype = (entry->d_type == DT_DIR ? "directory" : "file");

      entrypath.resize(dirpath_len);
      entrypath.append(entry->d_name);

      if (stat(entrypath.c_str(), &entry_stat) == -1) {
        LOG_E("Failed to stat {} : {}", entrytype, entry->d_name);
        continue;
      }

      itoa(entry_stat.st_size, entrysize, 10);
      LOG_I("Found {} : {} ({} bytes)", entrytype, entry->d_name, entry_stat.st_size);

      std::string theSize;
      uint8_t     length      = strlen(entrysize);
      uint8_t     commaOffset = length % 3;

      for (uint8_t i = 0; i < length; ++i) {
        if (((i % 3) == commaOffset) && (i != 0)) {
          theSize += ',';
        }
        theSize += entrysize[i];
      }

      httpd_resp_sendstr_chunk(req, "<tr><td><a href=\"");
      httpd_resp_sendstr_chunk(req, url.c_str());
      httpd_resp_sendstr_chunk(req, "\">");
      httpd_resp_sendstr_chunk(req, escapeText(entry->d_name).c_str());
      httpd_resp_sendstr_chunk(req, "</a></td><td>");
      httpd_resp_sendstr_chunk(req, entrytype);
      httpd_resp_sendstr_chunk(req, "</td><td>");
      httpd_resp_sendstr_chunk(req, theSize.c_str());
      httpd_resp_sendstr_chunk(req, "</td><td>");
      httpd_resp_sendstr_chunk(req, "<form method=\"post\" action=\"/delete");
      httpd_resp_sendstr_chunk(req, url.c_str());
      httpd_resp_sendstr_chunk(req, "\"><button type=\"submit\">Delete</button></form>");
      httpd_resp_sendstr_chunk(req, "</td></tr>\n");
    }
    closedir(dir);

    httpd_resp_sendstr_chunk(req, "</tbody></table>");

    httpd_resp_sendstr_chunk(
      req, "<script>window.addEventListener(\"load\", function(){sortTable(0);})</script>"
      "</body></html>");

    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
  }

  static auto setContentTypeFromFile(httpd_req_t *req, const std::string &filename) -> esp_err_t {
    if (epubFilename(filename)) {
      return httpd_resp_set_type(req, "application/epub+zip");
    }

    return httpd_resp_set_type(req, "text/plain");
  }

  extern unsigned char hexToBin(char ch);

  static auto getPathFromUri(std::string &dest, const char *base_path, const char *uri)
  -> std::string {
    LOG_D("getPathFromUri, base_path: {}, uri: {}", base_path, uri);

    const size_t basePathLen = strlen(base_path);
    size_t       pathlen           = strlen(uri);

    const char * quest = strchr(uri, '?');
    if (quest) {
      pathlen = MIN(pathlen, quest - uri);
    }
    const char *hash = strchr(uri, '#');
    if (hash) {
      pathlen = MIN(pathlen, hash - uri);
    }

    std::string name;
    for (size_t i = 0; i < pathlen; ++i) {
      unsigned char c = uri[i];
      if (c == '%') {
        if (i + 2 >= pathlen || !isxdigit((unsigned char)uri[i+1]) || !isxdigit((unsigned char)uri[i+2])) return {};
        c = (hexToBin(uri[i+1]) << 4) | hexToBin(uri[i+2]);
        i += 2;
      }
      if (c < 32 || c == 127 || c == '\\' || c == ':' || (c == '/' && !name.empty())) return {};
      name += static_cast<char>(c);
    }
    if (name.empty() || name[0] != '/' || name == "/." || name == "/.." || name.size() > 128 ||
        (name.size() > 1 && (name.back() == ' ' || name.back() == '.'))) return {};
    dest = base_path + name;
    return dest.substr(basePathLen);
  }

  // ----- downloadHandler() -----

  static auto downloadHandler(httpd_req_t *req) -> esp_err_t {
    LOG_D("downloadHandler({}) {}", req->uri, (int)req->user_ctx);

    std::ifstream fd;
    struct stat   fileStat;

    std::string   filepath;
    std::string   filename =
      getPathFromUri(filepath, ((FileServerData *)req->user_ctx)->base_path, req->uri);

    LOG_D("filepath = {}, filename = {}", filepath, filename);

    if (filename.empty()) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid filename"); return ESP_FAIL; }
    if (filename.back() == '/') {
      return httpRespDirHtml(req, filepath.c_str());
    }

    if (stat(filepath.c_str(), &fileStat) == -1) {
      LOG_D("Filename: {}", filename);
      /* If file not present check if URL
       * corresponds to one of the hardcoded paths */
      if (filename.compare("/index.html") == 0) {
        return indexHtmlGetHandler(req);
      } else if (filename.compare("/favicon.ico") == 0) {
        return faviconGetHandler(req);
      }
      LOG_E("Failed to stat file : {}", filepath);
      httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File does not exist");
      return ESP_FAIL;
    }

    fd.open(filepath.c_str(), std::ios::binary);
    if (!fd.is_open()) {
      LOG_E("Failed to read existing file : {}", filepath);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read existing file");
      return ESP_FAIL;
    }

    LOG_I("Sending file : {} ({} bytes)...", filename, fileStat.st_size);
    setContentTypeFromFile(req, filename);

    // Retrieve the pointer to scratch buffer for temporary storage
    char * chunk = ((FileServerData *)req->user_ctx)->scratch;
    size_t chunksize;
    do {
      fd.read(chunk, SCRATCH_BUFSIZE);
      chunksize = static_cast<size_t>(fd.gcount());

      if (chunksize > 0) {
        if (httpd_resp_send_chunk(req, chunk, chunksize) != ESP_OK) {
          fd.close();
          LOG_E("File sending failed!");
          httpd_resp_sendstr_chunk(req, NULL);
          httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to send file");
          return ESP_FAIL;
        }
      }
    } while (chunksize != 0);

    fd.close();
    LOG_I("File sending complete");

    /* Respond with an empty chunk to signal HTTP response completion */
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
  }

  // ----- uploadHandler() -----

  static auto uploadHandler(httpd_req_t *req) -> esp_err_t {
    LOG_D("uploadHandler({})", req->uri);

    std::ofstream fd;
    struct stat   fileStat;

    std::string   filepath;
    /* Skip leading "/upload" from URI to get filename */
    /* Note sizeof() counts NULL termination hence the -1 */
    std::string filename = getPathFromUri(filepath, ((FileServerData *)req->user_ctx)->base_path,
                                          req->uri + sizeof("/upload") - 1);
    if (!epubFilename(filename)) {
      LOG_E("Invalid filename : {}", filename);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid filename");
      return ESP_FAIL;
    }

    if (stat(filepath.c_str(), &fileStat) == 0) {
      LOG_E("File already exists : {}", filepath);
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "File already exists");
      return ESP_FAIL;
    }

    if (req->content_len > MAX_FILE_SIZE) {
      LOG_E("File too large : {} bytes", req->content_len);
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                          "File size must be less than " MAX_FILE_SIZE_STR "!");
      return ESP_FAIL;
    }

    fd.open(filepath.c_str(), std::ios::binary);
    if (!fd.is_open()) {
      LOG_E("Failed to create file : {}", filepath);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create file");
      return ESP_FAIL;
    }

    LOG_I("Receiving file : {}...", filename);

    /* Retrieve the pointer to scratch buffer for temporary storage */
    char *buf = ((FileServerData *)req->user_ctx)->scratch;
    int   received;

    /* Content length of the request gives
     * the size of the file being uploaded */
    int remaining = req->content_len;

    while (remaining > 0) {

      LOG_I("Remaining size : {}", remaining);
      if ((received = httpd_req_recv(req, buf, MIN(remaining, SCRATCH_BUFSIZE))) <= 0) {

        fd.close();
        unlink(filepath.c_str());

        LOG_E("File reception failed!");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to receive file");
        return ESP_FAIL;
      }

      /* Write buffer content to file on storage */
      if (received) {
        fd.write(buf, received);
      }
      if (!fd.good()) {
        /* Couldn't write everything to file!
         * Storage may be full? */
        fd.close();
        unlink(filepath.c_str());

        LOG_E("File write failed!");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Failed to write file to storage");
        return ESP_FAIL;
      }

      remaining -= received;
    }
    fd.close();
    if (!fd) {
      unlink(filepath.c_str());
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to finish writing file");
      return ESP_FAIL;
    }
    LOG_I("File reception complete");

    /* Redirect onto root to see the updated file list */
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_sendstr(req, "File uploaded successfully");
    return ESP_OK;
  }

  // ----- deleteHandler() -----

  static auto deleteHandler(httpd_req_t *req) -> esp_err_t {
    LOG_D("deleteHandler({})", req->uri);

    struct stat fileStat;

    std::string filepath;
    /* Skip leading "/delete" from URI to get filename */
    /* Note sizeof() counts NULL termination hence the -1 */
    std::string filename = getPathFromUri(filepath, ((FileServerData *)req->user_ctx)->base_path,
                                          req->uri + sizeof("/delete") - 1);
    if (!epubFilename(filename)) {
      LOG_E("Invalid filename : {}", filename);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid filename");
      return ESP_FAIL;
    }

    if (stat(filepath.c_str(), &fileStat) == -1) {
      LOG_E("File does not exist : {}", filepath);
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "File does not exist");
      return ESP_FAIL;
    }

    LOG_I("Deleting file : {}", filepath);
    unlink(filepath.c_str());

    int dotPos = filepath.size() - 5;
    if (filepath.substr(dotPos).compare(".epub") == 0) {
      filepath.replace(dotPos, 5, ".pars");

      if (stat(filepath.c_str(), &fileStat) != -1) {
        LOG_I("Deleting file : {}", filepath);
        unlink(filepath.c_str());
      }

      filepath.replace(dotPos, 5, ".locs");

      if (stat(filepath.c_str(), &fileStat) != -1) {
        LOG_I("Deleting file : {}", filepath);
        unlink(filepath.c_str());
      }

      filepath.replace(dotPos, 5, ".toc");

      if (stat(filepath.c_str(), &fileStat) != -1) {
        LOG_I("Deleting file : {}", filepath);
        unlink(filepath.c_str());
      }
    }

    /* Redirect onto root to see the updated file list */
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_sendstr(req, "File deleted successfully");
    return ESP_OK;
  }

  // ----- httpServerStart() -----

  static auto httpServerStart() -> esp_err_t {
    if (serverData != nullptr) {
      LOG_E("File server already started");
      return ESP_ERR_INVALID_STATE;
    }

    /* Allocate memory for server data */
    serverData = (FileServerData *)calloc(1, sizeof(FileServerData));
    if (serverData == nullptr) {
      LOG_E("Failed to allocate memory for server data");
      return ESP_ERR_NO_MEM;
    }
    snprintf(serverData->base_path, sizeof(serverData->base_path), "%s", ReaderPaths::books());

    httpd_config_t httpd_config = HTTPD_DEFAULT_CONFIG();

    httpd_config.max_open_sockets = 4;

    int32_t port = 80;
    config.get(Config::Ident::PORT, &port);
    httpd_config.uri_match_fn = httpd_uri_match_wildcard;
    httpd_config.server_port  = static_cast<uint16_t>(port);

    LOG_I("Starting HTTP Server on port {}...", port);
    esp_err_t res = httpd_start(&server, &httpd_config);
    if (res != ESP_OK) {
      free(serverData);
      serverData = nullptr;
      LOG_E("Failed to start file server ({})!", esp_err_to_name(res));
      return ESP_FAIL;
    }

    httpd_uri_t file_download = { .uri      = "/*", // Match all URIs of type /path/to/file
                                  .method   = HTTP_GET,
                                  .handler  = downloadHandler,
                                  .user_ctx = serverData };

    httpd_register_uri_handler(server, &file_download);

    httpd_uri_t file_upload = { .uri    = "/upload/*", // Match all URIs of type /upload/path/to/file
                                .method = HTTP_POST,
                                .handler  = uploadHandler,
                                .user_ctx = serverData };

    httpd_register_uri_handler(server, &file_upload);

    httpd_uri_t file_delete = { .uri    = "/delete/*", // Match all URIs of type /delete/path/to/file
                                .method = HTTP_POST,
                                .handler  = deleteHandler,
                                .user_ctx = serverData };

    httpd_register_uri_handler(server, &file_delete);

    return ESP_OK;
  }

  // ----- httpServerStop() -----

  static void httpServerStop() {
    if (serverData != nullptr) {
      httpd_stop(server);
      free(serverData);
      serverData = nullptr;
    }
  }

  auto startWebServer(WebServerMode serverMode) -> bool {
    pageLocs.stopControlTask();

    MsgViewer::show(
      MsgViewer::MsgType::WIFI, false, true, "Web Server Starting",
      "The Web server is now establishing the connexion with the WiFi router. Please wait.");

    #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
      #define MSG "Tap the screen"
    #else
      #define MSG "Press a key"
    #endif

    if (((serverMode == WebServerMode::STA) && wifi.startSta()) ||
        ((serverMode == WebServerMode::AP) && wifi.startAp())) {
      if (httpServerStart() == ESP_OK) {
        esp_ip4_addr_t ip = wifi.getIpAddress();
        MsgViewer::show(MsgViewer::MsgType::WIFI, true, true, "Web Server",
                        "The Web server is now running at ip " IPSTR ". To stop it, please " MSG
                        ".",
                        IP2STR(&ip));
      } else {
        MsgViewer::show(
          MsgViewer::MsgType::ALERT, true, true, "Web Server Failed",
          "The Web server was not able to start. Correct the situation and try again.");
        wifi.stop();
      }
    } else {
      MsgViewer::show(
        MsgViewer::MsgType::ALERT, true, true, "WiFi Startup Failed",
        "WiFi was not able to start the connection. Correct the situation and try again.");
      wifi.stop();
    }

    return true;
  }

  void stopWebServer() {
    httpServerStop();
    wifi.stop();
  }

  // Headless variant used by the regression test: no MsgViewer calls, no
  // pageLocs.stopControlTask().  Returns true if both WiFi and the HTTP server
  // started successfully.
  auto startWebServerHeadless(WebServerMode serverMode) -> bool {
    bool wifiOk = (serverMode == WebServerMode::STA) ? wifi.startSta() : wifi.startAp();
    if (!wifiOk) {
      LOG_E("S7: WiFi failed to start");
      return false;
    }
    if (httpServerStart() != ESP_OK) {
      LOG_E("S7: HTTP server failed to start");
      wifi.stop();
      return false;
    }
    esp_ip4_addr_t ip = wifi.getIpAddress();
    LOG_I("S7: Web server running at {}.{}.{}.{}", IP2STR(&ip));
    return true;
  }

#endif