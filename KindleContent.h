// KindleContent.h
// Ground truth for "did this book really download?" in the new Kindle app.
//
// Pressing a Download button proves nothing: the app silently drops presses
// that arrive while it is busy (see KindleUia.cpp), and its Download buttons
// vanish whenever a row scrolls out of the virtualised list, downloaded or not.
// What does not lie is the app's content folder - every downloaded book gets a
//
//   %LOCALAPPDATA%\Packages\AMZNKindle.AmazonKindleReadingApp_<id>\
//       LocalState\Classic\Content\<ASIN>_EBOK
//
// folder once Kindle has fetched it. Kindle queues downloads, so the folder
// appears a minute or more after the press (median ~80 s, worst seen ~5 min).

#pragma once

#include <windows.h>
#include <string>

namespace kcontent {

class ContentFolder
{
public:
    // Find the Kindle package's content folder. Returns false (and fills `err`)
    // if the Store app's package folder does not exist at all. The Content
    // folder itself may not exist yet on a fresh install; that is fine.
    bool Locate(std::wstring* err);

    bool Located() const { return !m_path.empty(); }
    const std::wstring& Path() const { return m_path; }

    // True once Kindle has written this book to disk (any <ASIN>_* folder, so
    // other content types are covered as well as the usual _EBOK).
    bool Has(const std::wstring& asin) const;

private:
    std::wstring m_path;   // ...\LocalState\Classic\Content, no trailing slash
};

} // namespace kcontent
