// Native documentation source checker; no Workers runtime dependency.
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <map>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <sstream>
#include <string_view>
namespace fs = std::filesystem;
namespace {
std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    std::ostringstream result;
    result << in.rdbuf();
    if (in.bad() || result.bad()) throw std::runtime_error("Read failed: " + path.string());
    return result.str();
}
std::string decode(std::string_view text) {
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            int a = hex(text[i + 1]), b = hex(text[i + 2]);
            if (a >= 0 && b >= 0) {
                char c = static_cast<char>(16 * a + b);
                if (!c) throw std::runtime_error("NUL in link");
                result += c; i += 2; continue;
            }
        }
        result += text[i];
    }
    return result;
}
bool inside(const fs::path& root, const fs::path& path) {
    auto rel = path.lexically_relative(root);
    return !rel.empty() && !rel.is_absolute() && *rel.begin() != "..";
}
void write(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) throw std::runtime_error("Write failed: " + path.string());
}
std::string html(std::string_view text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}
// Markdown heading slug for the linked source snapshot (not a Doxygen page ID).
std::string slug(std::string_view title) {
    std::string out;
    for (unsigned char c : title) {
        if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
        else if (c == ' ' || c == '-') out += '-';
        else if (c == '_') out += '_';
    }
    return out;
}
// Explicit Doxygen page IDs avoid path resolution depending on the invocation directory.
std::string page_id(const std::string& name) {
    if(name=="docs/index.md") return "index";
    std::string result="workers_doc_";
    for(unsigned char c:name) {
        if(std::isalnum(c)) result+=static_cast<char>(c);
        else { constexpr char hex[]="0123456789abcdef"; result+='_'+std::string{hex[c/16],hex[c%16]}; }
    }
    return result;
}
std::string anchor_for(const std::string& page,const std::string& fragment) {
    std::string id=page_id(page)+"_section_";
    for(char c:fragment) { if(c=='-') id+="_2d"; else if(c=='_') id+="_5f"; else id+=c; }
    return id;
}
struct SourceAssets {
    fs::path stage;
    std::map<std::string,std::set<std::string>> anchors;
    std::set<std::string> urls;
    std::map<std::string,std::set<std::string>> rendered_sections;
    std::set<std::string> rendered_pages, rendered_links;
    std::set<std::pair<std::string,std::string>> page_edges;
    std::string page_link(const std::string& from,const std::string& name,const std::string& fragment) {
        auto url=page_id(name)+".html";
        if(!fragment.empty()) {
            if(!rendered_sections.at(name).contains(fragment)) throw std::runtime_error("Unresolved rendered page fragment: "+name+"#"+fragment);
            url+="#"+anchor_for(name,fragment);
        }
        rendered_links.insert(url);
        page_edges.emplace(page_id(from)+".html",url);
        return url;
    }
    void prepare_pages(const fs::path& root,const std::set<std::string>& pages) {
        for(const auto& name:pages) {
            if(!rendered_pages.insert(page_id(name)+".html").second) throw std::runtime_error("Duplicate rendered page ID: "+name);
            auto& sections=rendered_sections[name];
            std::istringstream input(read(root/name));
            bool fence=false; bool title=true; std::set<std::string> duplicates;
            for(std::string line;std::getline(input,line);) {
                const auto first=line.find_first_not_of(" \t");
                if(first!=std::string::npos && (line.compare(first,3,"```")==0 || line.compare(first,3,"~~~")==0)) { fence=!fence; continue; }
                if(fence || !line.starts_with('#')) continue;
                const auto start=line.find_first_not_of('#');
                if(start==std::string::npos || start>4 || line[start]!=' ') continue;
                if(title) { title=false; continue; }
                const auto id=slug(line.substr(start+1));
                // Only uniquely named sections can be addressed through a source fragment.
                if(!id.empty() && !sections.insert(id).second) duplicates.insert(id);
            }
            for(const auto& id:duplicates) sections.erase(id);
        }
    }
    void finish_pages() const {
        std::string list;
        for(const auto& page:rendered_pages) list+=page+'\n';
        write(stage/"rendered-pages.txt",list); list.clear();
        for(const auto& link:rendered_links) list+=link+'\n';
        if(rendered_links.empty()) throw std::runtime_error("Empty rendered page link inventory");
        write(stage/"rendered-links.txt",list); list.clear();
        for(const auto& [from,to]:page_edges) list+=from+"\t"+to+'\n';
        write(stage/"rendered-edges.tsv",list);
        std::cout<<"PASS: staged "<<rendered_pages.size()<<" page IDs (main page implicit), "<<rendered_links.size()<<" distinct rendered page references\n";
    }
    std::string link(const fs::path& root, const fs::path& path, const std::string& fragment) {
        const auto rel=path.lexically_relative(root).generic_string();
        if (!fs::is_regular_file(path) || rel.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /") != std::string::npos || rel.find(' ') != std::string::npos)
            throw std::runtime_error("Unsupported documentation asset: " + rel);
        const bool binary=path.extension()==".gz";
        const auto url="source/"+rel+(binary?"":".html");
        if (!anchors.contains(url)) {
            auto& ids=anchors[url];
            if (binary) {
                fs::create_directories((stage/"assets"/url).parent_path());
                fs::copy_file(path,stage/"assets"/url,fs::copy_options::overwrite_existing);
            } else {
                std::string result="<!doctype html>\n<html lang=\"en\"><meta charset=\"utf-8\"><title>Source: "+html(rel)+"</title><body>\n<h1>Source snapshot: "+html(rel)+"</h1>\n<p>Verbatim repository source; historical records may describe older releases.</p>\n<pre>";
                std::istringstream input(read(path));
                bool fence=false;
                for(std::string line;std::getline(input,line);) {
                    const auto first=line.find_first_not_of(" \t");
                    if(first!=std::string::npos && (line.compare(first,3,"```")==0 || line.compare(first,3,"~~~")==0)) fence=!fence;
                    if(!fence && path.extension()==".md" && line.starts_with('#')) {
                        auto start=line.find_first_not_of('#');
                        if(start!=std::string::npos && line[start]==' ') {
                            auto id=slug(line.substr(start+1));
                            if(!id.empty() && ids.insert(id).second) result+="<span id=\""+html(id)+"\"></span>";
                        }
                    }
                    result+=html(line)+'\n';
                }
                result+="</pre></body></html>\n";
                write(stage/"assets"/url,result);
            }
        }
        if(!fragment.empty() && !anchors.at(url).contains(fragment)) throw std::runtime_error("Unresolved source snapshot fragment: "+rel+"#"+fragment);
        const auto href=url+(fragment.empty()?"":"#"+fragment);
        urls.insert(href);
        return href;
    }
    void finish() const {
        std::string list;
        for(const auto& url:urls) list+=url+'\n';
        if(urls.empty()) throw std::runtime_error("Empty source reference inventory");
        write(stage/"source-links.txt",list);
        std::cout<<"PASS: staged "<<anchors.size()<<" source snapshots, "<<urls.size()<<" distinct local references\n";
    }
};
void verify_rendered(const fs::path& stage,const fs::path& rendered) {
    std::set<std::string> expected, found;
    std::istringstream links(read(stage/"source-links.txt"));
    for(std::string href;std::getline(links,href);) {
        if(!href.starts_with("source/") || !expected.insert(href).second) throw std::runtime_error("Invalid source link inventory");
        auto path=href.substr(0,href.find('#'));
        if(!fs::is_regular_file(rendered/path) || read(rendered/path)!=read(stage/"assets"/path))
            throw std::runtime_error("Missing or modified rendered source asset: "+path);
    }
    const std::regex href(R"xx(href\s*=\s*["'](?:\./)?(source/[^"']+)["'])xx");
    for(const auto& e:fs::recursive_directory_iterator(rendered)) {
        if(!e.is_regular_file() || e.path().extension()!=".html" || *e.path().lexically_relative(rendered).begin()=="source") continue;
        const auto text=read(e.path());
        for(std::sregex_iterator it(text.begin(),text.end(),href),end;it!=end;++it) {
            const auto target=(*it)[1].str();
            if(!expected.contains(target)) throw std::runtime_error("Unexpected rendered source reference: "+target);
            found.insert(target);
        }
    }
    for(const auto& url:expected) if(!found.contains(url)) throw std::runtime_error("Missing rendered source reference: "+url);
    if(expected.empty()) throw std::runtime_error("Empty rendered source link inventory");
    std::cout<<"PASS: all "<<expected.size()<<" rendered source references and asset bytes verified\n";
    std::set<std::string> page_files,page_links,seen;
    std::set<std::pair<std::string,std::string>> edges, observed;
    std::istringstream files(read(stage/"rendered-pages.txt")), references(read(stage/"rendered-links.txt"));
    const std::regex page_pattern(R"((index|workers_doc_[A-Za-z0-9_]+)\.html)");
    const std::regex attr(R"xx(href\s*=\s*["'](?:\./)?([^"']+)["'])xx");
    for(std::string file;std::getline(files,file);) {
        if(!std::regex_match(file,page_pattern) || !page_files.insert(file).second || !fs::is_regular_file(rendered/file) || fs::file_size(rendered/file)==0)
            throw std::runtime_error("Missing/invalid rendered page: "+file);
    }
    for(std::string link;std::getline(references,link);) {
        const auto hash=link.find('#'); const auto file=link.substr(0,hash);
        if(!page_files.contains(file) || !page_links.insert(link).second) throw std::runtime_error("Invalid rendered page link: "+link);
        if(hash!=std::string::npos) {
            const auto anchor=link.substr(hash+1); const auto target=read(rendered/file);
            if(target.find("id=\""+anchor+"\"")==std::string::npos && target.find("name=\""+anchor+"\"")==std::string::npos)
                throw std::runtime_error("Missing rendered section anchor: "+link);
        }
    }
    std::istringstream edge_input(read(stage/"rendered-edges.tsv"));
    for(std::string row;std::getline(edge_input,row);) {
        const auto tab=row.find('\t');
        if(tab==std::string::npos) throw std::runtime_error("Invalid rendered page edge");
        const auto from=row.substr(0,tab), to=row.substr(tab+1);
        if(!page_files.contains(from)||!page_links.contains(to)||!edges.emplace(from,to).second) throw std::runtime_error("Invalid rendered page edge: "+row);
    }
    for(const auto& file:page_files) {
        const auto text=read(rendered/file);
        for(std::sregex_iterator it(text.begin(),text.end(),attr),end;it!=end;++it) {
            const auto target=(*it)[1].str();
            if(page_links.contains(target)) { seen.insert(target); observed.emplace(file,target); }
        }
    }
    for(const auto& edge:edges) if(!observed.contains(edge)) throw std::runtime_error("Missing rendered page edge: "+edge.first+" -> "+edge.second);
    if(edges.empty()) throw std::runtime_error("Empty rendered page edge inventory");
    for(const auto& link:page_links) if(!seen.contains(link)) throw std::runtime_error("Missing rendered page reference: "+link);
    if(page_files.empty()||page_links.empty()) throw std::runtime_error("Empty rendered page inventory");
    std::cout<<"PASS: all "<<page_files.size()<<" rendered pages and "<<page_links.size()<<" page/section references verified\n";
}

}
int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--check-rendered") {
            verify_rendered(argv[2],argv[3]); return 0;
        }
        const bool staging=argc==4 && std::string_view(argv[1])=="--stage";
        if (argc != 2 && !staging) throw std::runtime_error("Usage: workers_docs_check SOURCE_ROOT | --stage SOURCE_ROOT STAGING_DIR | --check-rendered STAGING_DIR HTML_DIR");
        const auto root = fs::canonical(argv[staging?2:1]);
        SourceAssets assets{};
        if(staging) assets.stage=fs::path(argv[3]);
        std::istringstream manifest(read(root / "docs/current-pages.txt"));
        const std::regex link(R"(\[([^\[\]]+)\]\(([^\s)]+)\))");
        const std::regex scheme(R"(^[A-Za-z][A-Za-z0-9+.-]*:)");
        std::set<std::string> pages;
        for(std::string name;std::getline(manifest,name);) {
            if (!name.empty() && name.back()=='\r') name.pop_back();
            if(!name.empty() && !pages.insert(name).second) throw std::runtime_error("Duplicate page: "+name);
        }
        if(staging) assets.prepare_pages(root,pages);
        std::size_t links = 0;
        for (const auto& name:pages) {
            auto page = fs::canonical(root / name);
            if (!inside(root, page) || !fs::is_regular_file(page)) throw std::runtime_error("Invalid page: " + name);
            std::istringstream input(read(page));
            bool fence = false;
            std::size_t number = 0;
            std::string staged, block;
            bool title=true;
            std::size_t block_first=1;
            // Process a whole non-code paragraph, including wrapped Markdown link labels.
            // Blank lines and code fences delimit the grammar; never join fenced examples.
            auto flush=[&] {
                std::size_t copied=0;
                for (std::sregex_iterator it(block.begin(), block.end(), link), end; it != end; ++it) {
                    const auto pos=static_cast<std::size_t>(it->position());
                    if (pos && block[pos-1]=='!') continue;
                    auto dest=(*it)[2].str();
                    if (dest.starts_with('#') || std::regex_search(dest, scheme)) continue;
                    auto path=decode(dest.substr(0,dest.find('#')));
                    if(path.empty()) continue;
                    ++links;
                    auto resolved=fs::weakly_canonical(page.parent_path()/path);
                    if(!inside(root,resolved)||!fs::exists(resolved)) {
                        const auto line=block_first+std::count(block.begin(),block.begin()+pos,'\n');
                        throw std::runtime_error(name+":"+std::to_string(line)+": missing/invalid link "+dest);
                    }
                    if(staging) {
                        const auto hash=dest.find('#');
                        const auto fragment=hash==std::string::npos?std::string{}:decode(dest.substr(hash+1));
                        const auto target=resolved.lexically_relative(root).generic_string();
                        const auto url=pages.contains(target)?assets.page_link(name,target,fragment):assets.link(root,resolved,fragment);
                        staged+=block.substr(copied,pos-copied);
                        auto label=(*it)[1].str();
                        std::replace(label.begin(),label.end(),'\n',' ');
                        // Explicit HTML href avoids interpreting excluded Markdown as a page reference.
                        staged+="<a href=\""+html(url)+"\">"+html(label)+"</a>";
                        copied=pos+static_cast<std::size_t>(it->length());
                    }
                }
                staged+=block.substr(copied);
                block.clear();
            };
            for(std::string line;std::getline(input,line);) {
                ++number;
                const auto start=line.find_first_not_of(" \t\r");
                const bool delimiter=start!=std::string::npos&&(line.compare(start,3,"```")==0||line.compare(start,3,"~~~")==0);
                if(delimiter||fence||start==std::string::npos) {
                    flush();
                    staged+=line+'\n';
                    if(delimiter) fence=!fence;
                    continue;
                }
                if(staging && line.starts_with('#')) {
                    const auto start_heading=line.find_first_not_of('#');
                    if(start_heading!=std::string::npos && line[start_heading]==' ') {
                        if(title) {
                            if(start_heading!=1) throw std::runtime_error("Expected a level-one page title: "+name);
                            // Doxygen reserves the main-page ID via USE_MDFILE_AS_MAINPAGE.
                            if(name!="docs/index.md") line+=" {#"+page_id(name)+"}";
                            title=false;
                        } else {
                            const auto fragment=slug(line.substr(start_heading+1));
                            if(start_heading<=4 && assets.rendered_sections.at(name).contains(fragment)) line+=" {#"+anchor_for(name,fragment)+"}";
                        }
                    }
                }
                if(block.empty()) block_first=number;
                block+=line+'\n';
            }
            flush();
            if (staging) { if(title) throw std::runtime_error("Missing page title: "+name); write(assets.stage/"pages"/name,staged); }
            if (fence) throw std::runtime_error("Unclosed code fence: " + name);
        }
        if (!pages.contains("README.md") || !pages.contains("docs/index.md") || !pages.contains("docs/api/namespace_workers.md"))
            throw std::runtime_error("Incomplete current-page inventory");
        const auto header_root = root / "include/Workers";
        std::set<std::string> expected, actual;
        for (const auto& entry : fs::recursive_directory_iterator(header_root))
            if (entry.is_regular_file() && entry.path().extension() == ".hpp")
                expected.insert(entry.path().lexically_relative(header_root).generic_string());
        const std::regex header(R"(\[`Workers/([^`]+)`\]\(\.\./\.\./include/Workers/([^\)]+)\))");
        const auto inventory = read(root / "docs/api/namespace_workers.md");
        for (std::sregex_iterator it(inventory.begin(), inventory.end(), header), end; it != end; ++it) {
            auto name = (*it)[1].str();
            if (name != (*it)[2].str() || !actual.insert(name).second)
                throw std::runtime_error("Invalid/duplicate header entry: " + name);
        }
        if (expected.empty() || actual != expected) throw std::runtime_error("Public header inventory mismatch");
        if (staging) {
            assets.finish(); assets.finish_pages();
            // Doxygen treats the wildcard in this otherwise legal C++ comment as nested.
            // Render a one-line corrected documentation copy; the installed header stays exact.
            auto groups=read(root/"include/Workers/doxygen_groups.hpp");
            const std::string old="Internal docs cover src/** and contributor-oriented notes.";
            const auto pos=groups.find(old);
            if(pos==std::string::npos || groups.find(old,pos+old.size())!=std::string::npos) throw std::runtime_error("Unexpected documentation group comment");
            groups.replace(pos,old.size(),"Internal docs cover the source tree and contributor-oriented notes.");
            write(assets.stage/"headers/doxygen_groups.hpp",groups);
        }
        std::cout << "PASS: " << pages.size() << " current Markdown pages, " << links << " local paths\n"
                  << "PASS: exact public source header inventory (" << actual.size() << '/' << expected.size() << ")\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
