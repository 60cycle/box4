#pragma once
// Tells the editor when a newer release is out; it downloads and installs nothing. At most once a day, and only while
// a window is open, it asks GitHub's API for the latest release: one GET, with this version in the User-Agent. What it
// learnt is kept in Box4/update.json next to the roms folder, with the version the user chose to skip; "check": false
// there turns it off. On Linux JUCE loads libcurl only when the request is made: without libcurl there is no check.

#include <atomic>

#include <juce_audio_processors/juce_audio_processors.h>

#include "RomLibrary.h"

class UpdateCheck : private juce::Thread
{
public:
	struct Release { juce::String version, url; };

	UpdateCheck() : Thread("Box4 update check") {}

	~UpdateCheck() override
	{
		signalThreadShouldExit();
		{
			const juce::SpinLock::ScopedLockType l(m_lock);
			if (m_stream != nullptr) m_stream->cancel();
		}
		stopThread(10000);
	}

	// each window calls it when it opens; the first one in this process starts the check
	void start() { if (!m_started.exchange(true)) startThread(juce::Thread::Priority::low); }

	// the newer release once known, else empty; serial() changes whenever it does
	uint32_t serial() const { return m_serial.load(); }
	Release newer() const { const juce::SpinLock::ScopedLockType l(m_lock); return m_newer; }

	// the user doesn't want to hear about this version again
	void skip()
	{
		const auto r = newer();
		if (r.version.isEmpty()) return;
		auto state = load();
		state.getDynamicObject()->setProperty("skipped", r.version);
		store(state);
		publish({});
	}

	// x.y.z against x.y.z, as numbers; a missing part counts as 0
	static int compare(const juce::String& _a, const juce::String& _b)
	{
		juce::StringArray a, b;
		a.addTokens(_a, ".", "");
		b.addTokens(_b, ".", "");
		for (int i = 0; i < 3; ++i)
			if (const int d = a[i].getIntValue() - b[i].getIntValue()) return d;
		return 0;
	}

	static constexpr const char* kReleases = "https://github.com/60cycle/box4/releases/";	// the only pages it opens

private:
	// the latest release that is neither a draft nor a pre-release
	static constexpr const char* kApi = "https://api.github.com/repos/60cycle/box4/releases/latest";
	static constexpr juce::int64 kInterval = 24 * 60 * 60 * 1000;

	static juce::File file() { return RomLibrary::folder().getSiblingFile("update.json"); }

	static juce::var load()
	{
		auto v = juce::JSON::parse(file());
		return v.isObject() ? v : juce::var(new juce::DynamicObject());
	}

	static void store(const juce::var& _state)
	{
		file().getParentDirectory().createDirectory();
		file().replaceWithText(juce::JSON::toString(_state));
	}

	void publish(Release _r)
	{
		{
			const juce::SpinLock::ScopedLockType l(m_lock);
			m_newer = std::move(_r);
		}
		++m_serial;
	}

	void run() override
	{
		auto state = load();
		auto* o = state.getDynamicObject();
		if (!static_cast<bool>(state.getProperty("check", true))) return;

		const auto now = juce::Time::currentTimeMillis();
		const auto checked = static_cast<juce::int64>(state.getProperty("checked", 0));
		if (now - checked >= kInterval || now < checked)
		{
			juce::WebInputStream s(juce::URL(kApi), false);
			s.withExtraHeaders("Accept: application/vnd.github+json\r\nUser-Agent: Box4/" JucePlugin_VersionString)
				.withConnectionTimeout(8000);
			{
				const juce::SpinLock::ScopedLockType l(m_lock);
				m_stream = &s;
			}
			const bool connected = !threadShouldExit() && s.connect(nullptr);
			const auto text = connected ? s.readEntireStreamAsString() : juce::String();
			{
				const juce::SpinLock::ScopedLockType l(m_lock);
				m_stream = nullptr;
			}
			// offline: the next window to open in a new process tries again. With libcurl, connect() says yes to a
			// connection that failed too: only a status says that a server answered
			if (threadShouldExit() || !connected || s.getStatusCode() <= 0) return;

			// any answer counts as a check, so that an error (GitHub's rate limit) isn't asked again for a day
			o->setProperty("checked", now);
			const auto json = juce::JSON::parse(text);
			const auto version = json["tag_name"].toString().trimCharactersAtStart("vV");
			const auto url = json["html_url"].toString();
			if (s.getStatusCode() == 200 && version.isNotEmpty() && url.startsWith(kReleases))
			{
				o->setProperty("latest", version);
				o->setProperty("url", url);
			}
			store(state);
		}

		const Release latest{state["latest"].toString(), state["url"].toString()};
		if (compare(latest.version, JucePlugin_VersionString) > 0 && latest.version != state["skipped"].toString()
			&& latest.url.startsWith(kReleases))
			publish(latest);
	}

	mutable juce::SpinLock m_lock;
	Release m_newer;							// under m_lock
	juce::WebInputStream* m_stream = nullptr;	// under m_lock: the request under way, to cancel it
	std::atomic<uint32_t> m_serial{0};
	std::atomic<bool> m_started{false};
};
