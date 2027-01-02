// The pages the About panel links to. The same file in redbean, echodock and box4: change it in one, copy it to the
// others. The page sends a link's id, never an address, so that it can open nothing but these.
#pragma once

#include <juce_core/juce_core.h>

// the link's address, or an empty one for an id that isn't a link; _project is this plugin's repository
inline juce::URL familyLink(const juce::String& _id, const juce::String& _project)
{
	const juce::String org = "https://github.com/60cycle", repo = org + "/" + _project;
	if (_id == "site") return juce::URL(repo);
	if (_id == "releases") return juce::URL(repo + "/releases");
	if (_id == "issues") return juce::URL(repo + "/issues");
	if (_id == "org") return juce::URL(org);
	if (_id == "kofi") return juce::URL("https://ko-fi.com/patrickiel");
	if (_id == "redbean" || _id == "echodock" || _id == "box4") return juce::URL(org + "/" + _id);
	return {};
}
