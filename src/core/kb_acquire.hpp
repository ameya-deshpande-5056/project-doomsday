// PROJECT DOOMSDAY - optional connected knowledge acquisition.
// Network access is used only when an explicit acquisition/sync command is invoked.
// HTTP is performed by the system curl executable (no network library is linked into
// DOOMSDAY). When process network isolation is active, all acquisition is refused.
#pragma once

#include "kb_embed.hpp"
#include "kb_ingest.hpp"
#include "kb_store.hpp"

#include <string>
#include <vector>

namespace dd {

struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string content_type;
    std::string effective_url;
    std::string etag;
    std::string last_modified;
    std::string body;
    std::string error;
};

HttpResult kb_http_get(const std::string& url, int timeout_sec = 30, int max_retries = 1);

struct CrawlOptions {
    std::string collection = "general";
    std::string tags;
    int max_depth = 0;
    int max_pages = 20;
    int delay_ms = 300;
    int timeout_sec = 30;
    int max_retries = 1;
    bool same_domain = true;
    std::string source_id;   // internal: reuse an existing source record (sync)
};

struct AcquireReport {
    int fetched = 0;
    int added = 0;
    int updated = 0;
    int unchanged = 0;
    int duplicates = 0;
    int skipped = 0;
    int failed = 0;
    std::vector<std::string> messages;
    Json to_json() const;
};

struct AcquireResult {
    AcquireReport report;
    std::string source_id;
    std::string error;
};

// Single page acquisition (max depth 0).
AcquireResult kb_acquire_url(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                             const Embedder* embedder, const KbConfig& cfg);

// Feed (RSS/Atom) subscriptions: read linked entries and acquire each page.
AcquireResult kb_acquire_feed(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                              const Embedder* embedder, const KbConfig& cfg);

// Sitemap XML acquisition (including a one-level sitemap index).
AcquireResult kb_acquire_sitemap(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                                 const Embedder* embedder, const KbConfig& cfg);

// Bounded same-site crawl with robots.txt, delays, duplicate URL detection and depth limits.
AcquireResult kb_crawl_site(KnowledgeStore& store, const std::string& url, const CrawlOptions& opts,
                            const Embedder* embedder, const KbConfig& cfg);

// Clone a public git repository with the system git executable and ingest eligible files.
AcquireResult kb_acquire_repo(KnowledgeStore& store, const std::string& git_url, const CrawlOptions& opts,
                              const Embedder* embedder, const KbConfig& cfg);

// Import a text file of URLs (one per line; # comments). Works offline too for file paths?
// Only http/https URLs are accepted here.
AcquireReport kb_import_url_list(KnowledgeStore& store, const std::string& path, const CrawlOptions& opts,
                                 const Embedder* embedder, const KbConfig& cfg);

// Synchronize one source, or all sources if source_id is empty. Never deletes old knowledge.
AcquireReport kb_sync_sources(KnowledgeStore& store, const std::string& source_id, const Embedder* embedder,
                              const KbConfig& cfg, std::string* err = nullptr);

// Modular search provider. If cfg.search_command is configured, run it with the query and
// parse URL lines from stdout. Otherwise return an error that explains manual URL import.
bool kb_search_provider(const std::string& query, const KbConfig& cfg, std::vector<std::string>& urls,
                        std::string* err = nullptr);

bool kb_network_acquisition_blocked(std::string* err = nullptr);
std::string kb_url_host(const std::string& url);
std::string kb_normalize_url(const std::string& url);
std::vector<std::string> kb_parse_feed_links(const std::string& xml, const std::string& base_url);
std::vector<std::string> kb_parse_sitemap_links(const std::string& xml, const std::string& base_url);

} // namespace dd
