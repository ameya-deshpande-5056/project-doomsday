#include "kb_acquire.hpp"
#include "kb_extract.hpp"
#include "network_guard.hpp"
#include "sha256.hpp"
#include "util.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

#if !defined(_WIN32)

namespace dd {

namespace {

struct ProcResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

bool run_capture(const std::vector<std::string>& argv, ProcResult& res) {
    int out_pipe[2], err_pipe[2];
    if (pipe(out_pipe) != 0) return false;
    if (pipe(err_pipe) != 0) { close(out_pipe[0]); close(out_pipe[1]); return false; }
    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]); close(err_pipe[0]); close(err_pipe[1]);
        return false;
    }
    if (pid == 0) {
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]); close(out_pipe[1]); close(err_pipe[0]); close(err_pipe[1]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); close(devnull); }
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(out_pipe[1]);
    close(err_pipe[1]);
    struct pollfd fds[2];
    fds[0].fd = out_pipe[0]; fds[0].events = POLLIN;
    fds[1].fd = err_pipe[0]; fds[1].events = POLLIN;
    int open_count = 2;
    char buf[4096];
    while (open_count > 0) {
        int rc = poll(fds, 2, 200);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0) continue;
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t n = read(fds[i].fd, buf, sizeof(buf));
                if (n > 0) {
                    if (i == 0) res.out.append(buf, static_cast<size_t>(n));
                    else res.err.append(buf, static_cast<size_t>(n));
                    if (res.out.size() + res.err.size() > (64u << 20)) {
                        // Guard against runaway child output.
                        kill(pid, SIGKILL);
                    }
                } else if (n == 0) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --open_count;
                } else if (errno != EINTR) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --open_count;
                }
            }
        }
    }
    if (fds[0].fd >= 0) close(fds[0].fd);
    if (fds[1].fd >= 0) close(fds[1].fd);
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else res.exit_code = -1;
    return true;
}

std::string to_lower_str(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string host_of(const std::string& url) {
    size_t p = url.find("://");
    if (p == std::string::npos) return "";
    size_t start = p + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string host = end == std::string::npos ? url.substr(start) : url.substr(start, end - start);
    size_t at = host.rfind('@');
    if (at != std::string::npos) host = host.substr(at + 1);
    size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    return to_lower_str(host);
}

std::string url_path(const std::string& url) {
    size_t p = url.find("://");
    if (p == std::string::npos) return "/";
    size_t start = url.find('/', p + 3);
    if (start == std::string::npos) return "/";
    size_t end = url.find_first_of("?#", start);
    return end == std::string::npos ? url.substr(start) : url.substr(start, end - start);
}

std::string base_origin(const std::string& url) {
    size_t p = url.find("://");
    if (p == std::string::npos) return "";
    size_t slash = url.find('/', p + 3);
    return slash == std::string::npos ? url.substr(0, url.find_first_of("?#")) : url.substr(0, slash);
}

std::string extract_tag_text(const std::string& xml, size_t start, const std::string& tag) {
    std::string open = "<" + tag;
    size_t p = start;
    // find open tag after start
    while (true) {
        p = xml.find(open, p);
        if (p == std::string::npos) return "";
        if (p + open.size() < xml.size()) {
            char c = xml[p + open.size()];
            if (std::isspace(static_cast<unsigned char>(c)) || c == '>' || c == '/') break;
        }
        ++p;
    }
    size_t gt = xml.find('>', p);
    if (gt == std::string::npos) return "";
    std::string close = "</" + tag + ">";
    size_t end = to_lower_str(xml).find(close, gt);
    if (end == std::string::npos) return "";
    return trim(decode_html_entities(xml.substr(gt + 1, end - gt - 1)));
}

std::string xml_attr(const std::string& tag, const std::string& name) {
    std::string low = to_lower_str(tag);
    std::string key = to_lower_str(name) + "=";
    size_t p = low.find(key);
    if (p == std::string::npos) return "";
    size_t i = p + key.size();
    if (i >= tag.size()) return "";
    if (tag[i] == '"' || tag[i] == '\'') {
        char q = tag[i++];
        size_t end = tag.find(q, i);
        if (end == std::string::npos) return "";
        return decode_html_entities(tag.substr(i, end - i));
    }
    size_t end = i;
    while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>') ++end;
    return decode_html_entities(tag.substr(i, end - i));
}

bool url_looks_http(const std::string& u) {
    return u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0;
}

void sleep_ms(int ms) {
    if (ms <= 0) return;
    usleep(static_cast<useconds_t>(ms) * 1000u);
}

struct Robots {
    bool disallow_all = false;
    std::vector<std::string> disallow;
    int crawl_delay_ms = 0;
};

class RobotsCache {
public:
    explicit RobotsCache(int timeout, int retries) : timeout_(timeout), retries_(retries) {}
    bool allowed(const std::string& url, std::string& robots_url, std::string& err) {
        std::string origin = base_origin(url);
        std::string host = host_of(url);
        auto it = cache_.find(origin);
        if (it == cache_.end()) {
            Robots r;
            auto res = kb_http_get(origin + "/robots.txt", timeout_, retries_);
            if (res.status == 401 || res.status == 403) {
                r.disallow_all = true;
            } else if (res.ok && res.status >= 200 && res.status < 300) {
                parse_robots(res.body, r);
            }
            cache_[origin] = r;
            it = cache_.find(origin);
        }
        const Robots& r = it->second;
        if (r.disallow_all) {
            err = "robots.txt forbids automated access for this host";
            robots_url = origin + "/robots.txt";
            return false;
        }
        std::string path = url_path(url);
        for (const auto& pre : r.disallow) {
            if (!pre.empty() && path.rfind(pre, 0) == 0) {
                err = "disallowed by robots.txt rule: " + pre;
                robots_url = origin + "/robots.txt";
                return false;
            }
        }
        return true;
    }
    int crawl_delay_ms(const std::string& url) {
        auto it = cache_.find(base_origin(url));
        return it == cache_.end() ? 0 : it->second.crawl_delay_ms;
    }
    static void parse_robots(const std::string& body, Robots& r) {
        std::vector<std::string> agents;
        bool in_rules = false;
        std::istringstream ss(body);
        std::string line;
        while (std::getline(ss, line)) {
            size_t hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);
            std::string t = trim(line);
            if (t.empty()) continue;
            size_t colon = t.find(':');
            if (colon == std::string::npos) continue;
            std::string key = to_lower_str(trim(t.substr(0, colon)));
            std::string val = trim(t.substr(colon + 1));
            if (key == "user-agent") {
                if (in_rules) { agents.clear(); in_rules = false; }
                agents.push_back(to_lower_str(val));
            } else if (key == "disallow" || key == "crawl-delay") {
                bool applies = false;
                for (const auto& a : agents) {
                    if (a == "*" || a.find("doomsday") != std::string::npos) applies = true;
                }
                if (applies) {
                    in_rules = true;
                    if (key == "disallow" && !val.empty()) r.disallow.push_back(val);
                    if (key == "crawl-delay") {
                        double sec = std::atof(val.c_str());
                        if (sec > 0) r.crawl_delay_ms = static_cast<int>(sec * 1000.0);
                    }
                }
            }
        }
    }
private:
    std::map<std::string, Robots> cache_;
    int timeout_;
    int retries_;
};

void update_source_record(KnowledgeStore& store, const CrawlOptions& opts, const std::string& type,
                          const std::string& url, const std::string& last_hash, const std::string& status,
                          std::string& source_id) {
    KbSource s;
    if (!opts.source_id.empty() && store.get_source(opts.source_id, s)) {
        source_id = opts.source_id;
    } else {
        source_id = kb_new_source_id();
        s.id = source_id;
        s.created_at = iso_utc_now();
    }
    s.collection_id = opts.collection;
    if (s.type.empty() || opts.source_id.empty()) s.type = type;
    s.url = url;
    Json settings = Json::object();
    settings["collection"] = opts.collection;
    settings["tags"] = opts.tags;
    settings["max_depth"] = opts.max_depth;
    settings["max_pages"] = opts.max_pages;
    settings["delay_ms"] = opts.delay_ms;
    settings["timeout_sec"] = opts.timeout_sec;
    settings["max_retries"] = opts.max_retries;
    settings["same_domain"] = opts.same_domain;
    s.settings_json = settings.dump();
    s.last_sync_at = iso_utc_now();
    if (!last_hash.empty()) s.last_hash = last_hash;
    s.status = status;
    store.save_source(s, nullptr);
}

CrawlOptions options_from_source(const KbSource& s, const KbConfig& cfg) {
    (void)cfg;
    CrawlOptions o;
    o.source_id = s.id;
    Json j;
    if (!s.settings_json.empty()) {
        std::string err;
        if (Json::parse(s.settings_json, j, &err)) {
            o.collection = j.at("collection").as_string(o.collection);
            o.tags = j.at("tags").as_string(o.tags);
            o.max_depth = j.at("max_depth").as_int32(o.max_depth);
            o.max_pages = j.at("max_pages").as_int32(o.max_pages);
            o.delay_ms = j.at("delay_ms").as_int32(o.delay_ms);
            o.timeout_sec = j.at("timeout_sec").as_int32(o.timeout_sec);
            o.max_retries = j.at("max_retries").as_int32(o.max_retries);
            o.same_domain = j.at("same_domain").as_bool(o.same_domain);
        }
    }
    if (o.collection.empty()) o.collection = "general";
    return o;
}

void ingest_one(KnowledgeStore& store, const std::string& requested_url, const HttpResult& http,
                const CrawlOptions& opts, const Embedder* embedder, const KbConfig& cfg,
                AcquireReport& report) {
    ++report.fetched;
    if (!http.ok) {
        ++report.failed;
        report.messages.push_back("FAILED " + requested_url + ": " + http.error);
        return;
    }
    if (http.status < 200 || http.status >= 300) {
        ++report.failed;
        report.messages.push_back("FAILED " + requested_url + ": HTTP " + std::to_string(http.status));
        return;
    }
    IngestOptions io;
    io.collection = opts.collection;
    io.tags = opts.tags;
    io.url = kb_normalize_url(requested_url);
    io.mime_type = kb_detect_mime(requested_url, http.content_type, http.body);
    io.acquisition_status = "acquired";
    io.http_status = http.status;
    io.retrieval_date = iso_utc_now();
    IngestResult r = kb_ingest_bytes(store, http.body, io, embedder, cfg);
    if (!r.ok) {
        ++report.failed;
        report.messages.push_back("FAILED " + requested_url + ": " + r.error);
        return;
    }
    if (r.added) { ++report.added; report.messages.push_back("ADDED " + requested_url); }
    else if (r.updated) { ++report.updated; report.messages.push_back("UPDATED " + requested_url + " (previous version kept)"); }
    else if (r.unchanged) { ++report.unchanged; report.messages.push_back("UNCHANGED " + requested_url); }
    else if (r.duplicate) { ++report.duplicates; report.messages.push_back("DUPLICATE " + requested_url + ": " + r.warning); }
    if (!r.warning.empty() && !r.duplicate) report.messages.push_back("  note: " + r.warning);
    if (!http.effective_url.empty() && kb_normalize_url(http.effective_url) != io.url) {
        report.messages.push_back("  redirected to: " + http.effective_url);
    }
    // Persist response cache metadata on the matching source record.
    if (!opts.source_id.empty()) {
        KbSource s;
        if (store.get_source(opts.source_id, s)) {
            s.etag = http.etag;
            s.last_modified = http.last_modified;
            store.save_source(s, nullptr);
        }
    }
}

AcquireResult single_page(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                          const Embedder* embedder, const KbConfig& cfg, const std::string& source_type,
                          RobotsCache* robots_ptr) {
    AcquireResult out;
    std::string err;
    if (!store.init(&err)) { out.error = err; return out; }
    if (kb_network_acquisition_blocked(&err)) { out.error = err; return out; }
    std::string norm = kb_normalize_url(url);
    if (!url_looks_http(norm)) { out.error = "only http:// and https:// URLs are supported: " + url; return out; }
    RobotsCache local_robots(opts.timeout_sec, opts.max_retries);
    RobotsCache& robots = robots_ptr ? *robots_ptr : local_robots;
    std::string reason, robots_url;
    if (!robots.allowed(norm, robots_url, reason)) {
        ++out.report.skipped;
        out.report.messages.push_back("SKIPPED " + norm + ": " + reason);
        return out;
    }
    int delay = std::max(opts.delay_ms, robots.crawl_delay_ms(norm));
    if (delay > 0) sleep_ms(delay);
    HttpResult http = kb_http_get(norm, opts.timeout_sec, opts.max_retries);
    ingest_one(store, norm, http, opts, embedder, cfg, out.report);
    std::string status = out.report.failed ? "failed" : "ok";
    update_source_record(store, opts, source_type, norm, http.etag.empty() ? "" : http.etag, status, out.source_id);
    return out;
}

} // namespace

std::string kb_url_host(const std::string& url) { return host_of(url); }

std::string kb_normalize_url(const std::string& url_in) {
    std::string url = trim(url_in);
    size_t hash = url.find('#');
    if (hash != std::string::npos) url = url.substr(0, hash);
    size_t p = url.find("://");
    if (p == std::string::npos) return url;
    std::string scheme = to_lower_str(url.substr(0, p));
    std::string rest = url.substr(p + 3);
    size_t slash = rest.find('/');
    std::string host = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    host = to_lower_str(host);
    if (scheme == "http" && host.size() > 3 && host.substr(host.size() - 3) == ":80") host = host.substr(0, host.size() - 3);
    if (scheme == "https" && host.size() > 4 && host.substr(host.size() - 4) == ":443") host = host.substr(0, host.size() - 4);
    return scheme + "://" + host + path;
}

bool kb_network_acquisition_blocked(std::string* err) {
    if (seccomp_filter_active()) {
        if (err) *err = "network acquisition is blocked in this process (network isolation is active). "
                        "Run the acquisition command without --isolate-network and with network_isolation=false; "
                        "offline retrieval still works while isolated.";
        return true;
    }
    return false;
}

HttpResult kb_http_get(const std::string& url, int timeout_sec, int max_retries) {
    HttpResult r;
    if (kb_network_acquisition_blocked(&r.error)) return r;
    if (!url_looks_http(url)) { r.error = "unsupported URL scheme (use http or https)"; return r; }
    char body_tmpl[] = "/tmp/dd-http-body-XXXXXX";
    int body_fd = mkstemp(body_tmpl);
    if (body_fd < 0) { r.error = "cannot create temporary file"; return r; }
    close(body_fd);
    char hdr_tmpl[] = "/tmp/dd-http-hdr-XXXXXX";
    int hdr_fd = mkstemp(hdr_tmpl);
    if (hdr_fd < 0) { unlink(body_tmpl); r.error = "cannot create temporary file"; return r; }
    close(hdr_fd);
    if (max_retries < 0) max_retries = 0;
    std::vector<std::string> argv = {
        "curl", "-sS", "-L", "--max-redirs", "5",
        "--max-time", std::to_string(std::max(5, timeout_sec)),
        "--connect-timeout", "10",
        "--retry", std::to_string(max_retries), "--retry-delay", "1",
        "--max-filesize", "67108864",
        "-A", "Doomsday/1.0 (offline-first knowledge acquisition; respects robots.txt)",
        "-D", hdr_tmpl, "-o", body_tmpl,
        "-w", "%{http_code}|%{content_type}|%{url_effective}",
        url
    };
    ProcResult pr;
    bool launched = run_capture(argv, pr);
    if (!launched) {
        unlink(body_tmpl); unlink(hdr_tmpl);
        r.error = "failed to run curl";
        return r;
    }
    if (pr.exit_code != 0) {
        r.error = trim(pr.err);
        if (r.error.empty()) r.error = "curl failed with exit code " + std::to_string(pr.exit_code);
        if (r.error.find("Could not resolve") != std::string::npos) r.error = "network unavailable: " + r.error;
        unlink(body_tmpl); unlink(hdr_tmpl);
        return r;
    }
    std::string meta = trim(pr.out);
    size_t p1 = meta.find('|');
    size_t p2 = p1 == std::string::npos ? std::string::npos : meta.find('|', p1 + 1);
    if (p1 != std::string::npos) {
        r.status = std::atoi(meta.substr(0, p1).c_str());
        r.content_type = p2 == std::string::npos ? meta.substr(p1 + 1) : meta.substr(p1 + 1, p2 - p1 - 1);
        if (p2 != std::string::npos) r.effective_url = meta.substr(p2 + 1);
    }
    std::string body, err;
    if (read_file(body_tmpl, body, &err)) r.body = std::move(body);
    std::string headers;
    if (read_file(hdr_tmpl, headers, &err)) {
        std::istringstream hs(headers);
        std::string line;
        while (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string low = to_lower_str(line);
            if (low.rfind("etag:", 0) == 0) r.etag = trim(line.substr(5));
            else if (low.rfind("last-modified:", 0) == 0) r.last_modified = trim(line.substr(14));
        }
    }
    unlink(body_tmpl);
    unlink(hdr_tmpl);
    r.ok = true;
    if (r.effective_url.empty()) r.effective_url = url;
    return r;
}

std::vector<std::string> kb_parse_feed_links(const std::string& xml, const std::string& base_url) {
    std::vector<std::string> links;
    std::string low = to_lower_str(xml);
    // RSS: <item> ... <link>URL</link>
    size_t p = 0;
    while ((p = low.find("<item", p)) != std::string::npos) {
        size_t end = low.find("</item>", p);
        if (end == std::string::npos) end = xml.size();
        std::string block = xml.substr(p, end - p);
        std::string bl = to_lower_str(block);
        size_t linkp = bl.find("<link");
        if (linkp != std::string::npos) {
            size_t gt = block.find('>', linkp);
            if (gt != std::string::npos) {
                std::string tag = block.substr(linkp, gt - linkp + 1);
                std::string href = xml_attr(tag, "href");
                std::string url = !href.empty() ? href : trim(decode_html_entities(block.substr(gt + 1, bl.find("</link>", gt) == std::string::npos ? std::string::npos : bl.find("</link>", gt) - gt - 1)));
                if (!url.empty()) {
                    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
                        // Resolve relative to base origin.
                        std::string origin = base_origin(base_url);
                        if (url[0] == '/') url = origin + url;
                        else url = origin + "/" + url;
                    }
                    links.push_back(kb_normalize_url(url));
                }
            }
        }
        p = end + 7;
    }
    // Atom: <entry> ... <link href="..."/>
    p = 0;
    while ((p = low.find("<entry", p)) != std::string::npos) {
        size_t end = low.find("</entry>", p);
        if (end == std::string::npos) end = xml.size();
        std::string block = xml.substr(p, end - p);
        std::string bl = to_lower_str(block);
        size_t lp = bl.find("<link");
        if (lp != std::string::npos) {
            size_t gt = block.find('>', lp);
            if (gt != std::string::npos) {
                std::string tag = block.substr(lp, gt - lp + 1);
                std::string href = xml_attr(tag, "href");
                if (!href.empty() && (href.rfind("http://", 0) == 0 || href.rfind("https://", 0) == 0)) {
                    links.push_back(kb_normalize_url(href));
                }
            }
        }
        p = end + 8;
    }
    std::sort(links.begin(), links.end());
    links.erase(std::unique(links.begin(), links.end()), links.end());
    return links;
}

std::vector<std::string> kb_parse_sitemap_links(const std::string& xml, const std::string& base_url) {
    (void)base_url;
    std::vector<std::string> links;
    size_t p = 0;
    while ((p = xml.find("<loc>", p)) != std::string::npos) {
        size_t end = xml.find("</loc>", p + 5);
        if (end == std::string::npos) break;
        std::string url = trim(decode_html_entities(xml.substr(p + 5, end - p - 5)));
        if (url_looks_http(url)) links.push_back(kb_normalize_url(url));
        p = end + 6;
    }
    std::sort(links.begin(), links.end());
    links.erase(std::unique(links.begin(), links.end()), links.end());
    return links;
}

AcquireResult kb_acquire_url(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                             const Embedder* embedder, const KbConfig& cfg) {
    CrawlOptions o = opts;
    o.max_depth = 0;
    return single_page(store, url, o, embedder, cfg, "page", nullptr);
}

AcquireResult kb_crawl_site(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                            const Embedder* embedder, const KbConfig& cfg) {
    AcquireResult out;
    std::string err;
    if (!store.init(&err)) { out.error = err; return out; }
    if (kb_network_acquisition_blocked(&err)) { out.error = err; return out; }
    if (!url_looks_http(url)) { out.error = "only http:// and https:// URLs are supported: " + url; return out; }
    int max_depth = std::max(0, opts.max_depth);
    int max_pages = std::max(1, opts.max_pages);
    std::string start = kb_normalize_url(url);
    std::string start_host = host_of(start);
    RobotsCache robots(opts.timeout_sec, opts.max_retries);
    struct Item { std::string url; int depth; };
    std::vector<Item> queue{{start, 0}};
    std::set<std::string> visited;
    size_t head = 0;
    int pages = 0;
    while (head < queue.size() && pages < max_pages) {
        Item item = queue[head++];
        std::string norm = kb_normalize_url(item.url);
        if (visited.count(norm)) { ++out.report.duplicates; continue; }
        visited.insert(norm);
        if (!url_looks_http(norm)) { ++out.report.skipped; continue; }
        if (opts.same_domain && item.depth > 0 && host_of(norm) != start_host) continue;
        std::string reason, robots_url;
        if (!robots.allowed(norm, robots_url, reason)) {
            ++out.report.skipped;
            out.report.messages.push_back("SKIPPED " + norm + ": " + reason);
            continue;
        }
        int delay = std::max(opts.delay_ms, robots.crawl_delay_ms(norm));
        if (delay > 0) sleep_ms(delay);
        HttpResult http = kb_http_get(norm, opts.timeout_sec, opts.max_retries);
        ++pages;
        if (http.ok && http.status >= 200 && http.status < 300) {
            std::string eff = kb_normalize_url(http.effective_url);
            if (!eff.empty() && eff != norm) {
                if (visited.count(eff)) {
                    ++out.report.duplicates;
                    out.report.messages.push_back("DUPLICATE redirect " + norm + " -> " + eff);
                    continue;
                }
                visited.insert(eff);
            }
            // Canonical URL detection.
            std::string canonical;
            if (kb_detect_mime(norm, http.content_type, http.body) == "text/html") canonical = kb_extract_canonical(http.body, http.effective_url);
            if (!canonical.empty()) {
                canonical = kb_normalize_url(canonical);
                if (canonical != norm && visited.count(canonical)) {
                    ++out.report.duplicates;
                    out.report.messages.push_back("DUPLICATE canonical " + norm + " -> " + canonical);
                    continue;
                }
                visited.insert(canonical);
            }
            ingest_one(store, norm, http, opts, embedder, cfg, out.report);
            if (item.depth < max_depth) {
                std::string mime = kb_detect_mime(norm, http.content_type, http.body);
                if (mime == "text/html") {
                    auto links = kb_extract_links(http.body, http.effective_url);
                    for (const auto& l : links) {
                        std::string ln = kb_normalize_url(l);
                        if (!url_looks_http(ln) || visited.count(ln)) continue;
                        if (opts.same_domain && host_of(ln) != start_host) continue;
                        if (queue.size() < static_cast<size_t>(max_pages) * 8) queue.push_back({ln, item.depth + 1});
                    }
                }
            }
        } else {
            ingest_one(store, norm, http, opts, embedder, cfg, out.report);
        }
    }
    if (pages >= max_pages) out.report.messages.push_back("page limit reached: " + std::to_string(max_pages));
    std::string status = out.report.failed ? "partial-failure" : "ok";
    update_source_record(store, opts, "crawl", start, "", status, out.source_id);
    return out;
}

AcquireResult kb_acquire_feed(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                              const Embedder* embedder, const KbConfig& cfg) {
    AcquireResult out;
    std::string err;
    if (!store.init(&err)) { out.error = err; return out; }
    if (kb_network_acquisition_blocked(&err)) { out.error = err; return out; }
    std::string norm = kb_normalize_url(url);
    if (!url_looks_http(norm)) { out.error = "only http:// and https:// URLs are supported"; return out; }
    HttpResult feed = kb_http_get(norm, opts.timeout_sec, opts.max_retries);
    ++out.report.fetched;
    if (!feed.ok || feed.status < 200 || feed.status >= 300) {
        out.error = "feed fetch failed: " + (feed.ok ? "HTTP " + std::to_string(feed.status) : feed.error);
        update_source_record(store, opts, "feed", norm, "", "failed", out.source_id);
        return out;
    }
    auto links = kb_parse_feed_links(feed.body, feed.effective_url);
    if (links.empty()) out.report.messages.push_back("no entries found in feed: " + norm);
    int max_pages = std::max(1, opts.max_pages);
    RobotsCache robots(opts.timeout_sec, opts.max_retries);
    int count = 0;
    for (const auto& link : links) {
        if (count >= max_pages) { out.report.messages.push_back("feed page limit reached (" + std::to_string(max_pages) + ")"); break; }
        CrawlOptions o = opts;
        o.source_id.clear();
        std::string reason, robots_url;
        if (!robots.allowed(link, robots_url, reason)) {
            ++out.report.skipped;
            out.report.messages.push_back("SKIPPED " + link + ": " + reason);
            continue;
        }
        int delay = std::max(opts.delay_ms, robots.crawl_delay_ms(link));
        if (delay > 0) sleep_ms(delay);
        HttpResult page = kb_http_get(link, opts.timeout_sec, opts.max_retries);
        ingest_one(store, link, page, o, embedder, cfg, out.report);
        ++count;
    }
    update_source_record(store, opts, "feed", norm, Sha256::hex(feed.body), out.report.failed ? "partial-failure" : "ok", out.source_id);
    return out;
}

AcquireResult kb_acquire_sitemap(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                                 const Embedder* embedder, const KbConfig& cfg) {
    AcquireResult out;
    std::string err;
    if (!store.init(&err)) { out.error = err; return out; }
    if (kb_network_acquisition_blocked(&err)) { out.error = err; return out; }
    std::string norm = kb_normalize_url(url);
    if (!url_looks_http(norm)) { out.error = "only http:// and https:// URLs are supported"; return out; }
    HttpResult sm = kb_http_get(norm, opts.timeout_sec, opts.max_retries);
    ++out.report.fetched;
    if (!sm.ok || sm.status < 200 || sm.status >= 300) {
        out.error = "sitemap fetch failed: " + (sm.ok ? "HTTP " + std::to_string(sm.status) : sm.error);
        update_source_record(store, opts, "sitemap", norm, "", "failed", out.source_id);
        return out;
    }
    std::vector<std::string> pages;
    std::string low = to_lower_str(sm.body);
    if (low.find("<sitemapindex") != std::string::npos) {
        auto subs = kb_parse_sitemap_links(sm.body, sm.effective_url);
        int n = 0;
        for (const auto& sub : subs) {
            if (n++ >= 10) break;
            HttpResult s2 = kb_http_get(sub, opts.timeout_sec, opts.max_retries);
            ++out.report.fetched;
            if (!s2.ok || s2.status < 200 || s2.status >= 300) {
                out.report.messages.push_back("sitemap index entry failed: " + sub);
                continue;
            }
            auto ls = kb_parse_sitemap_links(s2.body, s2.effective_url);
            pages.insert(pages.end(), ls.begin(), ls.end());
        }
    } else {
        pages = kb_parse_sitemap_links(sm.body, sm.effective_url);
    }
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    int max_pages = std::max(1, opts.max_pages);
    RobotsCache robots(opts.timeout_sec, opts.max_retries);
    int count = 0;
    for (const auto& link : pages) {
        if (count >= max_pages) { out.report.messages.push_back("sitemap page limit reached (" + std::to_string(max_pages) + ")"); break; }
        if (opts.same_domain && host_of(link) != host_of(norm)) continue;
        std::string reason, robots_url;
        if (!robots.allowed(link, robots_url, reason)) {
            ++out.report.skipped;
            out.report.messages.push_back("SKIPPED " + link + ": " + reason);
            continue;
        }
        int delay = std::max(opts.delay_ms, robots.crawl_delay_ms(link));
        if (delay > 0) sleep_ms(delay);
        HttpResult page = kb_http_get(link, opts.timeout_sec, opts.max_retries);
        CrawlOptions o = opts;
        o.source_id.clear();
        ingest_one(store, link, page, o, embedder, cfg, out.report);
        ++count;
    }
    update_source_record(store, opts, "sitemap", norm, Sha256::hex(sm.body), out.report.failed ? "partial-failure" : "ok", out.source_id);
    return out;
}

AcquireResult kb_acquire_repo(KnowledgeStore& store, const std::string& git_url, const CrawlOptions& opts,
                              const Embedder* embedder, const KbConfig& cfg) {
    AcquireResult out;
    std::string err;
    if (!store.init(&err)) { out.error = err; return out; }
    if (kb_network_acquisition_blocked(&err)) { out.error = err; return out; }
    char tmpl[] = "/tmp/dd-repo-XXXXXX";
    char* dir = mkdtemp(tmpl);
    if (!dir) { out.error = "cannot create temporary directory"; return out; }
    std::string repo_dir = dir;
    ProcResult clone;
    bool ran = run_capture({"git", "clone", "--depth", "1", "--", git_url, repo_dir}, clone);
    if (!ran || clone.exit_code != 0) {
        out.error = "git clone failed: " + trim(clone.err.empty() ? clone.out : clone.err);
        fs::remove_all(repo_dir);
        update_source_record(store, opts, "repo", git_url, "", "failed", out.source_id);
        return out;
    }
    std::string commit;
    ProcResult rev;
    if (run_capture({"git", "-C", repo_dir, "rev-parse", "HEAD"}, rev) && rev.exit_code == 0) commit = trim(rev.out);
    std::vector<std::string> files;
    std::error_code ec;
    auto end = fs::recursive_directory_iterator();
    for (auto it = fs::recursive_directory_iterator(repo_dir, fs::directory_options::skip_permission_denied, ec);
         it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!it->is_regular_file(ec)) continue;
        std::string rel = fs::relative(it->path(), repo_dir, ec).generic_string();
        if (rel.rfind(".git/", 0) == 0 || rel.find("/.git/") != std::string::npos) continue;
        if (it->file_size(ec) > (2u << 20) || it->file_size(ec) == 0) continue;
        std::string ext = to_lower_str(it->path().extension().string());
        static const std::set<std::string> ok_ext = {
            ".md", ".markdown", ".txt", ".rst", ".org", ".html", ".htm", ".json", ".csv", ".tsv",
            ".c", ".h", ".cc", ".cpp", ".hpp", ".py", ".js", ".ts", ".jsx", ".tsx", ".java", ".go",
            ".rs", ".sh", ".sql", ".css", ".yaml", ".yml", ".toml", ".ini", ".cfg", ".xml", ".cmake"
        };
        std::string base = to_lower_str(it->path().filename().string());
        if (!ok_ext.count(ext) && base.rfind("readme", 0) != 0 && base.rfind("license", 0) != 0 && base != "makefile" && base != "dockerfile") continue;
        files.push_back(rel);
    }
    std::sort(files.begin(), files.end());
    for (const auto& rel : files) {
        std::string path = path_join(repo_dir, rel);
        std::string bytes;
        if (!read_file(path, bytes, &err)) continue;
        IngestOptions io;
        io.collection = opts.collection;
        io.tags = opts.tags;
        io.url = git_url + "#" + rel;
        io.title = rel;
        io.mime_type = kb_detect_mime(path, "", bytes);
        if (io.mime_type == "text/plain") {
            // Treat supported source extensions as code so line ranges are preserved.
            io.mime_type = "text/plain";
        }
        io.acquisition_status = "acquired";
        io.http_status = 0;
        io.retrieval_date = iso_utc_now();
        ++out.report.fetched;
        IngestResult r = kb_ingest_bytes(store, bytes, io, embedder, cfg);
        if (!r.ok) { ++out.report.failed; out.report.messages.push_back("FAILED " + rel + ": " + r.error); continue; }
        if (r.added) { ++out.report.added; }
        else if (r.updated) { ++out.report.updated; }
        else if (r.unchanged) { ++out.report.unchanged; }
        else if (r.duplicate) { ++out.report.duplicates; }
        if (!r.warning.empty() && !r.duplicate) out.report.messages.push_back("  note: " + r.warning);
    }
    update_source_record(store, opts, "repo", git_url, commit, out.report.failed ? "partial-failure" : "ok", out.source_id);
    fs::remove_all(repo_dir);
    return out;
}

AcquireReport kb_import_url_list(KnowledgeStore& store, const std::string& path, const CrawlOptions& opts,
                                 const Embedder* embedder, const KbConfig& cfg) {
    AcquireReport report;
    std::string text, err;
    if (!read_file(absolute_path(expand_user(path)), text, &err)) {
        report.failed++;
        report.messages.push_back("ERROR: " + err);
        return report;
    }
    std::istringstream ss(text);
    std::string line;
    int count = 0;
    int max_pages = std::max(1, opts.max_pages);
    while (std::getline(ss, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (!url_looks_http(t)) {
            report.skipped++;
            report.messages.push_back("SKIPPED non-http URL: " + t);
            continue;
        }
        if (count >= max_pages) { report.messages.push_back("URL list limit reached"); break; }
        CrawlOptions o = opts;
        o.max_depth = 0;
        o.source_id.clear();
        AcquireResult r = single_page(store, t, o, embedder, cfg, "page", nullptr);
        if (!r.error.empty()) { report.failed++; report.messages.push_back("FAILED " + t + ": " + r.error); }
        else {
            report.fetched += r.report.fetched;
            report.added += r.report.added;
            report.updated += r.report.updated;
            report.unchanged += r.report.unchanged;
            report.duplicates += r.report.duplicates;
            report.skipped += r.report.skipped;
            report.failed += r.report.failed;
            report.messages.insert(report.messages.end(), r.report.messages.begin(), r.report.messages.end());
        }
        ++count;
    }
    return report;
}

AcquireReport kb_sync_sources(KnowledgeStore& store, const std::string& source_id, const Embedder* embedder,
                              const KbConfig& cfg, std::string* err) {
    AcquireReport total;
    std::string e;
    if (!store.init(&e)) { if (err) *err = e; return total; }
    if (kb_network_acquisition_blocked(&e)) {
        if (err) *err = e;
        total.failed++;
        total.messages.push_back("ERROR: " + e);
        return total;
    }
    std::vector<KbSource> sources;
    if (!source_id.empty()) {
        KbSource s;
        if (!store.get_source(source_id, s)) {
            if (err) *err = "source not found: " + source_id;
            return total;
        }
        sources.push_back(s);
    } else {
        sources = store.list_sources();
    }
    if (sources.empty()) total.messages.push_back("No configured sources to synchronize.");
    for (const auto& s : sources) {
        std::string started = iso_utc_now();
        CrawlOptions o = options_from_source(s, cfg);
        o.source_id = s.id;
        AcquireResult r;
        if (s.type == "feed") r = kb_acquire_feed(store, s.url, o, embedder, cfg);
        else if (s.type == "sitemap") r = kb_acquire_sitemap(store, s.url, o, embedder, cfg);
        else if (s.type == "repo") r = kb_acquire_repo(store, s.url, o, embedder, cfg);
        else if (s.type == "crawl") {
            o.max_depth = std::max(1, o.max_depth);
            r = kb_crawl_site(store, s.url, o, embedder, cfg);
        } else r = kb_acquire_url(store, s.url, o, embedder, cfg);
        AcquireReport part = r.report;
        if (!r.error.empty()) { ++part.failed; part.messages.push_back("ERROR: " + r.error); }
        total.fetched += part.fetched;
        total.added += part.added;
        total.updated += part.updated;
        total.unchanged += part.unchanged;
        total.duplicates += part.duplicates;
        total.skipped += part.skipped;
        total.failed += part.failed;
        for (const auto& m : part.messages) total.messages.push_back("[" + s.url + "] " + m);
        std::string status = r.error.empty() ? (part.failed ? "partial-failure" : "ok") : "failed";
        std::string details = "fetched=" + std::to_string(part.fetched) + " added=" + std::to_string(part.added) +
                              " updated=" + std::to_string(part.updated) + " unchanged=" + std::to_string(part.unchanged) +
                              " duplicates=" + std::to_string(part.duplicates) + " skipped=" + std::to_string(part.skipped) +
                              " failed=" + std::to_string(part.failed);
        if (!r.error.empty()) details += " error=" + r.error;
        store.add_sync_log(s.id, started, iso_utc_now(), status, details, nullptr);
        // Update the source status/retry timestamp.
        KbSource updated;
        if (store.get_source(s.id, updated)) {
            updated.status = status;
            updated.last_sync_at = iso_utc_now();
            store.save_source(updated, nullptr);
        }
    }
    return total;
}

bool kb_search_provider(const std::string& query, const KbConfig& cfg, std::vector<std::string>& urls,
                        std::string* err) {
    urls.clear();
    if (trim(cfg.search_command).empty()) {
        if (err) {
            *err = "No search provider is configured. DOOMSDAY does not scrape search engines by default. "
                   "Save result URLs to a text file and run 'doomsday kb import-urls <file>', "
                   "or configure an explicit search command with: doomsday kb config set search_command '<command>'";
        }
        return false;
    }
    ProcResult pr;
    if (!run_capture({"/bin/sh", "-c", cfg.search_command + " \"$1\"", "doomsday-search", query}, pr)) {
        if (err) *err = "failed to start search command";
        return false;
    }
    if (pr.exit_code != 0) {
        if (err) *err = "search command failed: " + trim(pr.err.empty() ? pr.out : pr.err);
        return false;
    }
    std::istringstream ss(pr.out);
    std::string line;
    while (std::getline(ss, line)) {
        std::string t = trim(line);
        if (url_looks_http(t)) urls.push_back(kb_normalize_url(t));
    }
    std::sort(urls.begin(), urls.end());
    urls.erase(std::unique(urls.begin(), urls.end()), urls.end());
    return true;
}

Json AcquireReport::to_json() const {
    Json j = Json::object();
    j["fetched"] = fetched;
    j["added"] = added;
    j["updated"] = updated;
    j["unchanged"] = unchanged;
    j["duplicates"] = duplicates;
    j["skipped"] = skipped;
    j["failed"] = failed;
    Json m = Json::array();
    for (const auto& s : messages) m.push_back(s);
    j["messages"] = m;
    return j;
}

} // namespace dd

#else // _WIN32: stubs

namespace dd {

HttpResult kb_http_get(const std::string&, int, int) { HttpResult r; r.error = "knowledge acquisition is not supported on Windows in this build"; return r; }
AcquireResult kb_acquire_url(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireResult r; r.error = "not supported on Windows"; return r; }
AcquireResult kb_acquire_feed(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireResult r; r.error = "not supported on Windows"; return r; }
AcquireResult kb_acquire_sitemap(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireResult r; r.error = "not supported on Windows"; return r; }
AcquireResult kb_crawl_site(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireResult r; r.error = "not supported on Windows"; return r; }
AcquireResult kb_acquire_repo(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireResult r; r.error = "not supported on Windows"; return r; }
AcquireReport kb_import_url_list(KnowledgeStore&, const std::string&, const CrawlOptions&, const Embedder*, const KbConfig&) { AcquireReport r; r.failed = 1; r.messages.push_back("not supported on Windows"); return r; }
AcquireReport kb_sync_sources(KnowledgeStore&, const std::string&, const Embedder*, const KbConfig&, std::string* err) { if (err) *err = "not supported on Windows"; AcquireReport r; r.failed = 1; return r; }
bool kb_search_provider(const std::string&, const KbConfig&, std::vector<std::string>&, std::string* err) { if (err) *err = "not supported on Windows"; return false; }
bool kb_network_acquisition_blocked(std::string* err) { if (err) *err = "not supported on Windows"; return true; }
std::string kb_url_host(const std::string& u) { (void)u; return ""; }
std::string kb_normalize_url(const std::string& u) { return u; }
std::vector<std::string> kb_parse_feed_links(const std::string&, const std::string&) { return {}; }
std::vector<std::string> kb_parse_sitemap_links(const std::string&, const std::string&) { return {}; }

} // namespace dd

#endif // _WIN32
