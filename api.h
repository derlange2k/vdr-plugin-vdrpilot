/*
 * api.h: What the HTTP server needs to control a VDR
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_API_H
#define __VDRPILOT_API_H

#include <map>
#include <stdint.h>
#include <string>
#include <vector>

struct ApiRequest {
  std::string method;                      // GET, POST or DELETE
  std::vector<std::string> path;           // decoded, without the leading "api"
  std::map<std::string, std::string> args; // decoded
  std::string body;                        // only for POST
  std::string address;                     // of the client, for the log
  const std::string &Arg(const std::string &Name) const
  {
    static const std::string None;
    auto i = args.find(Name);
    return i != args.end() ? i->second : None;
  }
};

struct ApiReply {
  int status = 200;
  std::string body = "{}\n"; // JSON, unless there is another type
  std::string type;          // if set, the content type
  std::string fileName;      // if set, browsers save the body with this name
  std::string error;         // if set, 'message' explains it and 'body' is unused
  std::string message;
  static ApiReply Error(int Status, const std::string &Error, const std::string &Message)
  {
    ApiReply r;
    r.status = Status;
    r.error = Error;
    r.message = Message;
    return r;
  }
};

struct RecordingFiles {
  std::string directory;
  std::string name;
  double framesPerSecond = 0;
};

// All functions are called from several threads at the same time.
class Api {
public:
  virtual ~Api() {}
  // Returns true if the client may control the VDR. Address is an IPv4 address in
  // network byte order.
  virtual bool Allowed(uint32_t Address) = 0;
  virtual ApiReply Handle(const ApiRequest &Request) = 0;
  // Finds a recording by its id. The reply's 'error' is set if that's not possible.
  virtual ApiReply FindRecording(int Id, const ApiRequest &Request, RecordingFiles &Files) = 0;
  // Returns the output device's current picture as JPEG, or an empty string if it
  // has none. Width and Height may be 0.
  virtual std::string Grab(int Width, int Height, int Quality) = 0;
};

#endif //__VDRPILOT_API_H
