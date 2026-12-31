/*
 * http.c: A small HTTP server for playlists, segments and status
 *
 * See the README file for copyright information and how to reach the author.
 *
 *   GET /live/<channel>/index.m3u8[?client=<id>]   starts a stream
 *   GET /s/<session>/index.m3u8                    the running stream, see README
 *   GET /s/<session>/<rendition>.m3u8              playlist of one quality level or audio track
 *   GET /s/<session>/<rendition>/<n>.ts            media segment
 *   GET /grab.jpg[?width=&height=&quality=&channel=] picture of the current channel and menu
 *   GET /recording/<id>/index.m3u8, picture.jpg, clip.mp4  a recording, see API.md
 *   GET /stop[?client=<id>]                        ends the client's stream
 *   GET /status                                    codecs and running streams
 *   GET /logo/<name>.png[?v=<version>]             logo of a channel
 *   GET, POST, DELETE /api/...                     controls VDR, see vdrapi.c
 *   GET /, /<file>                                 the web app, if there is one
 */

#include "http.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <utility>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define MAX_CONNECTIONS 64
#define MAX_DENIED       8 // connections of clients that only get an error message
#define MAX_HEADER    8192
#define IDLE_SECONDS    20 // how long to wait for the next request...
#define HEADER_SECONDS  10 // ...and for the rest of it...
#define MAX_BODY  (4 * 1024 * 1024) // a list of channels
#define BODY_SECONDS    30
#define MAX_FILE  (16 * 1024 * 1024)
#define DENIED_SECONDS   3 // ...or for all of it if access is denied

static std::string UrlDecode(const std::string &s)
{
  std::string r;
  for (size_t i = 0; i < s.size(); i++) {
      if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
         r += char(strtol(s.substr(i + 1, 2).c_str(), NULL, 16));
         i += 2;
         }
      else
         r += s[i];
      }
  return r;
}

static std::vector<std::string> Split(const std::string &s, char Delimiter)
{
  std::vector<std::string> r;
  size_t start = 0;
  for (size_t i = 0; i <= s.size(); i++) {
      if (i == s.size() || s[i] == Delimiter) {
         if (i > start)
            r.push_back(s.substr(start, i - start));
         start = i + 1;
         }
      }
  return r;
}

static bool StripSuffix(std::string &s, const char *Suffix)
{
  size_t n = strlen(Suffix);
  if (s.size() <= n || s.compare(s.size() - n, n, Suffix) != 0)
     return false;
  s.erase(s.size() - n);
  return true;
}

static std::string Lower(std::string s)
{
  for (char &c : s)
      c = char(tolower((unsigned char)c));
  return s;
}

static bool EndsWith(const std::string &s, const char *Suffix)
{
  size_t n = strlen(Suffix);
  return s.size() >= n && s.compare(s.size() - n, n, Suffix) == 0;
}

HttpServer::HttpServer(SessionManager &Manager, PictureGrabber &Grabber, AccessCheck Allowed, Api *Api)
:manager(Manager)
,grabber(Grabber)
,api(Api)
,allowed(Allowed)
{
}

HttpServer::~HttpServer()
{
  Stop();
}

void HttpServer::AddHostName(const std::string &Name)
{
  if (!Name.empty())
     hostNames.insert(Lower(Name));
}

bool HttpServer::Start(int Port)
{
  if (!webDirectory.empty()) {
     // The repository of the web app has its files in a sub-directory:
     if (access((webDirectory + "/index.html").c_str(), R_OK) != 0 && access((webDirectory + "/public/index.html").c_str(), R_OK) == 0)
        webDirectory += "/public";
     if (access((webDirectory + "/index.html").c_str(), R_OK) == 0)
        PilotLog(PLOG_INFO, "delivering the web app in %s", webDirectory.c_str());
     else {
        PilotLog(PLOG_ERROR, "can't read %s/index.html: %s", webDirectory.c_str(), strerror(errno));
        webDirectory.clear();
        }
     }
  char name[256] = "";
  if (gethostname(name, sizeof(name) - 1) == 0)
     AddHostName(name);
  listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener < 0)
     return false;
  fcntl(listener, F_SETFD, FD_CLOEXEC); // VDR starts external programs
  int on = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(Port);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(listener, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(listener, 16) < 0) {
     PilotLog(PLOG_ERROR, "can't listen on port %d: %s", Port, strerror(errno));
     close(listener);
     listener = -1;
     return false;
     }
  thread = std::thread(&HttpServer::Accept, this);
  PilotLog(PLOG_INFO, "listening on port %d", Port);
  return true;
}

void HttpServer::Stop(void)
{
  stopping = true;
  if (thread.joinable())
     thread.join();
  if (listener >= 0) {
     close(listener);
     listener = -1;
     }
  std::unique_lock<std::mutex> lock(mutex);
  for (auto &c : connections)
      shutdown(c.first, SHUT_RDWR);
  finished.wait(lock, [this] { return connections.empty(); });
}

// To be called with 'mutex' locked. If there are too many connections, the one that
// has been waiting longest for a request is closed. Otherwise clients that never
// send one could keep everybody else out.
bool HttpServer::MakeRoom(bool Allowed)
{
  const size_t limit = Allowed ? MAX_CONNECTIONS : MAX_DENIED;
  size_t all = 0, open = 0;
  std::pair<const int, Connection> *oldest = NULL;
  for (auto &c : connections) {
      if (c.second.allowed != Allowed)
         continue;
      all++;
      if (c.second.closing)
         continue;
      open++;
      if (c.second.waiting && (!oldest || c.second.since < oldest->second.since))
         oldest = &c;
      }
  if (open < limit)
     return true;
  if (!oldest || all >= 2 * limit)
     return false;
  oldest->second.closing = true;
  shutdown(oldest->first, SHUT_RDWR);
  return true;
}

void HttpServer::Accept(void)
{
  while (!stopping) {
        struct pollfd p = { listener, POLLIN, 0 };
        if (poll(&p, 1, 200) <= 0)
           continue;
        struct sockaddr_in a;
        socklen_t length = sizeof(a);
        int s = accept(listener, (struct sockaddr *)&a, &length);
        if (s < 0)
           continue;
        fcntl(s, F_SETFD, FD_CLOEXEC);
        int on = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifdef SO_NOSIGPIPE
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
        struct timeval timeout = { 20, 0 };
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        Connection connection;
        connection.allowed = allowed(a.sin_addr.s_addr);
        connection.since = Clock::now();
        std::lock_guard<std::mutex> lock(mutex);
        if (!MakeRoom(connection.allowed)) {
           close(s);
           continue;
           }
        try {
           connections[s] = connection;
           std::thread(&HttpServer::Serve, this, s, uint32_t(a.sin_addr.s_addr), connection.allowed).detach();
           }
        catch (const std::exception &) {
           connections.erase(s);
           close(s);
           }
        }
}

static bool SendAll(int Socket, const void *Data, size_t Size, int Flags = 0)
{
  const char *p = (const char *)Data;
  while (Size > 0) {
        ssize_t n = send(Socket, p, Size, MSG_NOSIGNAL | Flags);
        if (n < 0 && errno == EINTR)
           continue;
        if (n <= 0)
           return false;
        p += n;
        Size -= n;
        }
  return true;
}

// Returns the number of bytes, or 0 if there are none until Deadline.
static ssize_t Receive(int Socket, char *Buffer, size_t Size, Clock::time_point Deadline)
{
  for (;;) {
      auto left = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - Clock::now()).count();
      if (left <= 0)
         return 0;
      struct pollfd p = { Socket, POLLIN, 0 };
      int r = poll(&p, 1, int(left));
      if (r < 0 && errno == EINTR)
         continue;
      return r > 0 ? recv(Socket, Buffer, Size, 0) : 0;
      }
}

static std::string AddressString(uint32_t Ip)
{
  struct in_addr a;
  a.s_addr = Ip;
  char s[INET_ADDRSTRLEN] = "";
  inet_ntop(AF_INET, &a, s, sizeof(s));
  return s;
}

static std::vector<std::pair<std::string, std::string>> Arguments(const std::string &Query)
{
  std::vector<std::pair<std::string, std::string>> r;
  for (const std::string &p : Split(Query, '&')) {
      size_t e = p.find('=');
      if (e != std::string::npos)
         r.push_back({ p.substr(0, e), UrlDecode(p.substr(e + 1)) });
      }
  return r;
}

// The value of the header line with this name (in lower case), without spaces around it.
static std::string HeaderValue(const std::string &Header, const char *Name)
{
  std::string line = std::string("\r\n") + Name + ":";
  size_t p = Header.find(line);
  if (p == std::string::npos)
     return "";
  p += line.size();
  std::string s = Header.substr(p, Header.find("\r\n", p) - p);
  s.erase(0, s.find_first_not_of(" \t"));
  s.erase(s.find_last_not_of(" \t") + 1);
  return s;
}

void HttpServer::Serve(int Socket, uint32_t Ip, bool Allowed)
{
  const std::string Address = AddressString(Ip);
  std::string input;
  bool go = true;
  while (go && !stopping) {
        size_t end;
        {
          std::lock_guard<std::mutex> lock(mutex);
          Connection &c = connections[Socket];
          c.waiting = true;
          c.since = Clock::now();
        }
        // The time for a request is limited as a whole, not for each part of it:
        auto deadline = Clock::now() + std::chrono::seconds(!Allowed ? DENIED_SECONDS : input.empty() ? IDLE_SECONDS : HEADER_SECONDS);
        while ((end = input.find("\r\n\r\n")) == std::string::npos) {
              char buffer[2048];
              ssize_t n = input.size() < MAX_HEADER ? Receive(Socket, buffer, sizeof(buffer), deadline) : 0;
              if (n <= 0) {
                 go = false;
                 break;
                 }
              if (input.empty())
                 deadline = std::min(deadline, Clock::now() + std::chrono::seconds(HEADER_SECONDS));
              input.append(buffer, n);
              }
        if (!go)
           break;
        {
          std::lock_guard<std::mutex> lock(mutex);
          connections[Socket].waiting = false;
        }
        std::string header = input.substr(0, end);
        input.erase(0, end + 4);
        Request request;
        std::vector<std::string> line = Split(header.substr(0, header.find("\r\n")), ' ');
        if (line.size() != 3)
           break;
        request.method = line[0];
        size_t q = line[1].find('?');
        request.path = line[1].substr(0, q);
        request.query = q != std::string::npos ? line[1].substr(q + 1) : "";
        header = Lower(header);
        request.keepAlive = line[2] == "HTTP/1.1" && header.find("\r\nconnection: close") == std::string::npos;
        request.client = request.address = Address;
        request.ip = Ip;
        request.host = HeaderValue(header, "host");
        request.forwardedHost = HeaderValue(header, "x-forwarded-host");
        request.origin = HeaderValue(header, "origin");
        if (request.origin.empty() && header.find("\r\norigin:") != std::string::npos)
           request.origin = "null";
        request.knownTag = HeaderValue(header, "if-none-match");
        for (const std::string &p : Split(request.query, '&')) {
            if (p.compare(0, 7, "client=") == 0 && p.size() > 7)
               request.client = UrlDecode(p.substr(7));
            }
        // Without the body the beginning of the next request is unknown:
        const long long length = strtoll(HeaderValue(header, "content-length").c_str(), NULL, 10);
        if (length != 0 || header.find("\r\ntransfer-encoding:") != std::string::npos) {
           request.badBody = true;
           if (Allowed && request.method == "POST" && length > 0 && length <= MAX_BODY && header.find("\r\ntransfer-encoding:") == std::string::npos) {
              if (HeaderValue(header, "expect") == "100-continue" && !SendAll(Socket, "HTTP/1.1 100 Continue\r\n\r\n", 25))
                 break;
              auto end = Clock::now() + std::chrono::seconds(BODY_SECONDS);
              while (input.size() < size_t(length)) {
                    char buffer[16384];
                    ssize_t n = Receive(Socket, buffer, sizeof(buffer), end);
                    if (n <= 0)
                       break;
                    input.append(buffer, n);
                    }
              if (input.size() >= size_t(length)) {
                 request.body = input.substr(0, length);
                 input.erase(0, length);
                 request.badBody = false;
                 }
              }
           if (request.badBody)
              request.keepAlive = false;
           }

        Response response;
        if (Allowed)
           response = Handle(request);
        else {
           PilotLog(PLOG_INFO, "denied access from %s", Address.c_str());
           response = Error(403, "access_denied", "this address is not allowed by vdrpilothosts.conf");
           request.keepAlive = false;
           }
        const void *data = response.data ? (const void *)response.data->data() : response.body.data();
        size_t size = response.data ? response.data->size() : response.body.size();
        static const struct { int status; const char *text; } Texts[] = {
          { 200, "OK" }, { 304, "Not Modified" }, { 400, "Bad Request" }, { 403, "Forbidden" }, { 404, "Not Found" }, { 405, "Method Not Allowed" }, { 409, "Conflict" }, { 413, "Content Too Large" }, { 500, "Internal Server Error" }, { 501, "Not Implemented" }, { 503, "Service Unavailable" }, { 504, "Gateway Timeout" },
          };
        const char *text = "Error";
        for (auto &t : Texts) {
            if (t.status == response.status)
               text = t.text;
            }
        std::string s = "HTTP/1.1 " + std::to_string(response.status) + " " + text + "\r\nServer: vdrpilot\r\n";
        if (response.status != 304)
           s += "Content-Type: " + response.type + "\r\nContent-Length: " + std::to_string(size) + "\r\n";
        s += "Cache-Control: " + (response.maxAge ? "max-age=" + std::to_string(response.maxAge) : std::string(response.revalidate ? "no-cache" : "no-store")) + "\r\n";
        s += response.header + "Connection: " + (request.keepAlive ? "keep-alive" : "close") + "\r\n\r\n";
        go = SendAll(Socket, s.data(), s.size()) && (request.method == "HEAD" || SendAll(Socket, data, size)) && request.keepAlive;
        }
  std::lock_guard<std::mutex> lock(mutex);
  close(Socket);
  connections.erase(Socket);
  finished.notify_all();
}

HttpServer::Response HttpServer::Error(int Status, const std::string &Code, const std::string &Message)
{
  Response r;
  r.status = Status;
  r.body = "{\"error\":" + JsonString(Code) + ",\"message\":" + JsonString(Message) + "}\n";
  return r;
}

// A web page can make its own host name point to an address in the local network and
// then read everything from there ("DNS rebinding"). The browser still sends that name.
bool HttpServer::KnownHost(const Request &Request) const
{
  return Request.host.empty() || Request.ip == htonl(INADDR_LOOPBACK) // or a reverse proxy, which checks the name itself
         || KnownName(Request.host);
}

// Is this request from the web app delivered here? Its page has the same host as the
// request. A page elsewhere can neither fake its origin nor add the proxy's header. Its
// name must be known even if the request comes from a proxy, which may accept any name.
bool HttpServer::OwnPage(const Request &Request) const
{
  size_t p = Request.origin.find("://");
  if (webDirectory.empty() || p == std::string::npos)
     return false;
  std::string host = Request.origin.substr(p + 3);
  if (host.empty() || !KnownName(host))
     return false;
  if (host == Request.host)
     return true;
  for (std::string &name : Split(Request.forwardedHost, ',')) { // one for each proxy
      name.erase(0, name.find_first_not_of(" \t"));
      name.erase(name.find_last_not_of(" \t") + 1);
      if (host == name)
         return true;
      }
  return false;
}

bool HttpServer::KnownName(const std::string &Host) const
{
  std::string name = Host;
  if (!name.empty() && name[0] == '[')
     return true; // IPv6 address
  name = name.substr(0, name.find(':'));
  if (!name.empty() && name.back() == '.')
     name.pop_back();
  struct in_addr a;
  if (name.find('.') == std::string::npos || inet_pton(AF_INET, name.c_str(), &a) == 1 || hostNames.count(name))
     return true;
  // These can't be registered on the Internet:
  static const char *Local[] = { ".local", ".lan", ".home", ".internal", ".intranet", ".localdomain", ".home.arpa", ".fritz.box" };
  for (const char *suffix : Local) {
      if (EndsWith(name, suffix))
         return true;
      }
  return false;
}

HttpServer::Response HttpServer::HandleApi(const Request &Request, const std::vector<std::string> &Path)
{
  if (!api->Allowed(Request.ip))
     return Error(403, "access_denied", "this address is not allowed by svdrphosts.conf or vdrpilothosts.conf");
  ApiRequest request;
  request.method = Request.method == "HEAD" ? "GET" : Request.method;
  if (request.method != "GET" && request.method != "POST" && request.method != "DELETE")
     return Error(405, "method", "only GET, POST and DELETE are supported");
  for (size_t i = 1; i < Path.size(); i++)
      request.path.push_back(UrlDecode(Path[i]));
  for (auto &a : Arguments(Request.query))
      request.args[a.first] = a.second;
  if (Request.badBody)
     return Error(413, "bad_body", "the content is too large, incomplete or has no length");
  request.body = Request.body;
  request.address = Request.address;
  const bool isTeletext = teletext && request.method == "GET" && request.path.size() == 3 && request.path[0] == "teletext";
  ApiReply reply = isTeletext ? teletext->Get(request.path[1], request.path[2], request.Arg("subpage"), Request.client) : api->Handle(request);
  if (!reply.error.empty())
     return Error(reply.status, reply.error, reply.message);
  Response r;
  r.status = reply.status;
  r.body = reply.body;
  if (!reply.type.empty())
     r.type = reply.type;
  if (!reply.fileName.empty())
     r.header = "X-Content-Type-Options: nosniff\r\nContent-Disposition: attachment; filename=\"" + reply.fileName + "\"\r\n";
  return r;
}

// An optional argument that must not be negative.
static int64_t Number(const std::string &Value, int64_t Default)
{
  return Value.empty() ? Default : std::max(0LL, strtoll(Value.c_str(), NULL, 10));
}

static const char *PlaylistType = "application/vnd.apple.mpegurl";

HttpServer::Response HttpServer::HandleRecording(const Request &Request, const std::vector<std::string> &Path)
{
  if (!api->Allowed(Request.ip))
     return Error(403, "access_denied", "this address is not allowed by svdrphosts.conf or vdrpilothosts.conf");
  ApiRequest request;
  for (auto &a : Arguments(Request.query))
      request.args[a.first] = a.second;
  RecordingFiles files;
  ApiReply reply = api->FindRecording(atoi(Path[1].c_str()), request, files);
  if (!reply.error.empty())
     return Error(reply.status, reply.error, reply.message);
  Response r;
  std::string message;
  if (Path[2] == "picture.jpg") {
     std::lock_guard<std::mutex> lock(pictureMutex);
     int64_t position = Number(request.Arg("position"), -1);
     FramePtr frame = RecordingPicture(files.directory, files.framesPerSecond, stopping, position, message);
     if (!frame)
        return Error(404, "no_picture", message);
     const std::string &quality = request.Arg("quality");
     if (!RenderPicture(frame.get(), NULL, atoi(request.Arg("width").c_str()), atoi(request.Arg("height").c_str()), quality.empty() ? 80 : atoi(quality.c_str()), r.body, message))
        return Error(501, "no_encoder", message);
     r.type = "image/jpeg";
     r.header = "X-Position: " + std::to_string(position) + "\r\n";
     return r;
     }
  if (Path[2] == "clip.mp4") {
     std::shared_ptr<const CodecReport> codecs = manager.Codecs();
     if (codecs->video.name.empty() || !codecs->missingFilters.empty())
        return Error(501, "no_encoder", "there is no H.264 encoder, see /status");
     std::lock_guard<std::mutex> lock(clipMutex);
     int seconds = int(std::min<int64_t>(std::max<int64_t>(Number(request.Arg("seconds"), 5), 1), 10));
     int width = int(std::min<int64_t>(Number(request.Arg("width"), 640), 1280));
     if (stopping || !RecordingClip(files.directory, files.framesPerSecond, Number(request.Arg("position"), 0), seconds, width, codecs->video, stopping, r.body, message))
        return Error(404, "no_picture", message);
     r.type = "video/mp4";
     return r;
     }
  int status = 500;
  std::string code;
  std::shared_ptr<Session> session = manager.OpenRecording(files.directory, files.name, files.framesPerSecond, Request.client, status, code, message);
  if (!session)
     return Error(status, code, message);
  r.type = PlaylistType;
  r.body = session->MasterPlaylist("../../s/" + session->id + "/");
  return r;
}

// A file of the web app.
HttpServer::Response HttpServer::HandleFile(const Request &Request, const std::vector<std::string> &Path)
{
  const Response notFound = Error(404, "not_found", "there is nothing at this address");
  if (webDirectory.empty())
     return notFound;
  std::string name = webDirectory;
  for (const std::string &p : Path) {
      std::string part = UrlDecode(p);
      // Neither hidden files nor anything outside of the directory:
      if (part.empty() || part[0] == '.' || part.find('/') != std::string::npos || part.find('\0') != std::string::npos)
         return notFound;
      name += "/" + part;
      }
  if (Path.empty())
     name += "/index.html";
  static const struct { const char *suffix, *type; } Types[] = {
    { ".html", "text/html; charset=utf-8" }, { ".js", "text/javascript; charset=utf-8" }, { ".css", "text/css; charset=utf-8" },
    { ".json", "application/json" }, { ".webmanifest", "application/manifest+json" }, { ".txt", "text/plain; charset=utf-8" },
    { ".svg", "image/svg+xml" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" }, { ".ico", "image/x-icon" }, { ".woff2", "font/woff2" },
    };
  for (auto &t : Types) {
      if (EndsWith(name, t.suffix))
         return SendFile(Request, name, t.type);
      }
  return notFound;
}

HttpServer::Response HttpServer::SendFile(const Request &Request, const std::string &Name, const char *Type)
{
  const Response notFound = Error(404, "not_found", "there is nothing at this address");
  Response r;
  r.type = Type;
  int fd = open(Name.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
     return notFound;
  struct stat st;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= MAX_FILE;
  if (ok) {
     char tag[64];
     snprintf(tag, sizeof(tag), "\"%llx-%llx\"", (unsigned long long)st.st_mtime, (unsigned long long)st.st_size);
     r.revalidate = true;
     r.header = std::string("ETag: ") + tag + "\r\n"
                "X-Content-Type-Options: nosniff\r\n"
                "Referrer-Policy: same-origin\r\n" // with "no-referrer" some browsers send "Origin: null"
                "Content-Security-Policy: default-src 'self'; img-src 'self' blob: data:; media-src 'self' blob:; "
                "worker-src 'self' blob:; style-src 'self' 'unsafe-inline'; object-src 'none'; base-uri 'none'; "
                "form-action 'none'; frame-ancestors 'none'\r\n";
     if (Request.knownTag.find(tag) != std::string::npos)
        r.status = 304;
     else {
        r.body.resize(st.st_size);
        size_t size = 0;
        while (size < r.body.size()) {
              ssize_t n = read(fd, &r.body[size], r.body.size() - size);
              if (n < 0 && errno == EINTR)
                 continue;
              if (n <= 0)
                 break;
              size += n;
              }
        ok = size == r.body.size();
        }
     }
  close(fd);
  return ok ? r : notFound;
}

HttpServer::Response HttpServer::Handle(const Request &Request)
{
  // Browsers let any web page send requests to addresses in the local network, but
  // they add an "Origin" header. The app doesn't.
  if (!Request.origin.empty() && !OwnPage(Request))
     return Error(403, "web_page", "web pages must not control VDR");
  if (!KnownHost(Request))
     return Error(403, "unknown_host", "this host name is unknown, start the plugin with --host=<name> or use the IP address");
  std::vector<std::string> path = Split(Request.path, '/');
  if (!path.empty() && path[0] == "api" && api)
     return HandleApi(Request, path);
  if (Request.method != "GET" && Request.method != "HEAD")
     return Error(405, "method", "only GET is supported");
  Response r;
  if (path.size() == 1 && path[0] == "status") {
     r.body = manager.StatusJson();
     return r;
     }
  if (path.size() == 1 && path[0] == "stop") {
     manager.Leave(Request.client);
     r.body = "{}\n";
     return r;
     }
  if (path.size() == 1 && path[0] == "grab.jpg") {
     int status = 500, width = 0, height = 0, quality = 80;
     std::string channel, code, message;
     for (auto &a : Arguments(Request.query)) {
         const std::string &name = a.first, &value = a.second;
         if (name == "width")
            width = atoi(value.c_str());
         else if (name == "height")
            height = atoi(value.c_str());
         else if (name == "quality")
            quality = atoi(value.c_str());
         else if (name == "channel")
            channel = value;
         }
     r.type = "image/jpeg";
     if (channel.empty() && api) { // the output device also shows menus and recordings
        r.body = api->Grab(width, height, quality);
        if (!r.body.empty())
           return r;
        }
     r.body = grabber.Grab(channel, width, height, quality, status, code, message);
     if (r.body.empty())
        return Error(status, code, message);
     return r;
     }
  if (path.size() == 2 && path[0] == "logo" && logos) {
     std::string version;
     bool isCurrent = false;
     for (auto &a : Arguments(Request.query)) {
         if (a.first == "v")
            version = a.second;
         }
     const std::string file = logos->File(UrlDecode(path[1]), version, isCurrent);
     if (file.empty())
        return Error(404, "not_found", "there is no such logo");
     r = SendFile(Request, file, "image/png");
     if (isCurrent && r.status == 200)
        r.maxAge = 365 * 24 * 3600; // another version has another address
     return r;
     }
  if (path.size() == 3 && path[0] == "live" && path[2] == "index.m3u8") {
     int status = 500;
     std::string code, message;
     if (teletext)
        teletext->MakeWay(UrlDecode(path[1]), Request.client);
     std::shared_ptr<Session> session = manager.Open(UrlDecode(path[1]), Request.client, status, code, message);
     if (!session)
        return Error(status, code, message);
     r.type = PlaylistType;
     r.body = session->MasterPlaylist("../../s/" + session->id + "/");
     return r;
     }
  if (path.size() == 3 && path[0] == "recording" && (path[2] == "index.m3u8" || path[2] == "picture.jpg" || path[2] == "clip.mp4") && api)
     return HandleRecording(Request, path);
  if (path.size() >= 3 && path[0] == "s") {
     std::shared_ptr<Session> session = manager.Find(path[1]);
     if (!session)
        return Error(404, "session_ended", "this stream has ended, open the channel again");
     session->Touch();
     if (path.size() == 3 && StripSuffix(path[2], ".m3u8")) {
        r.type = PlaylistType;
        r.body = path[2] == "index" ? session->MasterPlaylist("") : session->MediaPlaylist(path[2]);
        if (!r.body.empty())
           return r;
        }
     else if (path.size() == 4 && StripSuffix(path[3], ".ts")) {
        r.type = "video/mp2t";
        r.data = session->GetSegment(path[2], strtoll(path[3].c_str(), NULL, 10));
        r.maxAge = 60;
        if (r.data)
           return r;
        }
     return Error(404, "not_found", "there is nothing at this address");
     }
  return HandleFile(Request, path);
}
