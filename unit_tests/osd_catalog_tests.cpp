#include "../utility/OsdCatalog.h"

#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <fstream>
#include <future>
#include <set>

namespace
{
namespace fs = std::filesystem;
using namespace osrv::osd;
const fs::path Bundled = "../../server_configs";
const std::string Address = "http://127.0.0.1:8080";
const auto Seed = "osd.config";
const auto State = "osd_state.json";

struct Directory
{
	const fs::path path =
			fs::temp_directory_path() / ("osrv-osd-" + boost::uuids::to_string(boost::uuids::random_generator()()));

	Directory()
	{
		fs::create_directory(path);
	}

	~Directory()
	{
		std::error_code error;
		fs::remove_all(path, error);
	}

	void SeedFromBundle() const
	{
		fs::copy_file(Bundled / Seed, path / Seed);
		fs::copy(Bundled / "osd_images", path / "osd_images", fs::copy_options::recursive);
	}
};

Overlay Plain(std::string source)
{
	Overlay overlay;
	overlay.source = std::move(source);
	overlay.text = "Camera & <label>";
	return overlay;
}
} // namespace

BOOST_AUTO_TEST_SUITE(OsdCatalog)

BOOST_AUTO_TEST_CASE(OlderEmptyAndMalformedSettings)
{
	Directory dir;
	BOOST_CHECK(Catalog(dir.path, Address).Snapshot()->empty());
	std::ofstream(dir.path / Seed) << R"({"assets":{},"overlays":[]})";
	BOOST_CHECK(Catalog(dir.path, Address).Assets().empty());
	std::ofstream(dir.path / Seed) << R"({"assets":{"escape":"../logo.png"},"overlays":[]})";
	BOOST_CHECK_THROW(Catalog(dir.path, Address), std::runtime_error);
	std::ofstream(dir.path / Seed) << R"({"assets":{},"overlays":[]})";
	std::ofstream(dir.path / State) << R"({"nextToken":1,"overlays":""})";
	BOOST_CHECK_THROW(Catalog(dir.path, Address), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(DefaultsAndImages)
{
	Directory dir;
	dir.SeedFromBundle();
	Catalog catalog(dir.path, Address);
	const auto initial = catalog.Snapshot();
	BOOST_REQUIRE_EQUAL(initial->size(), 3);
	BOOST_CHECK_EQUAL(initial->front().textType, "DateAndTime");
	BOOST_REQUIRE_EQUAL(initial->at(1).fields.size(), 1);
	BOOST_REQUIRE_EQUAL(initial->at(2).fields.size(), 1);
	BOOST_CHECK_EQUAL(initial->at(1).fields.front(), "PtzCoordinates");
	BOOST_CHECK_EQUAL(initial->at(2).fields.front(), "PtzOperation");
	const auto uri = catalog.ImageUri("emulator-mark");
	BOOST_CHECK_EQUAL(catalog.ImageId(uri), "emulator-mark");
	BOOST_CHECK_THROW(catalog.ImageId(uri + "/unknown"), Error);
	Overlay image;
	image.source = initial->front().source;
	image.image = catalog.ImageId(uri);
	const auto token = catalog.Create(image);
	BOOST_CHECK_EQUAL(Catalog(dir.path, "https://127.0.0.1:8443").Snapshot()->back().image, "emulator-mark");
	catalog.Delete(token);

	for (const auto& entry : *initial)
		catalog.Delete(entry.token);
	BOOST_CHECK(Catalog(dir.path, Address).Snapshot()->empty());
	auto next = catalog.Create(Plain("OtherSourceConfig"));
	BOOST_CHECK_NE(next, initial->front().token);
	std::ofstream(dir.path / "osd_images/emulator-mark.png", std::ios::binary) << "not a PNG";
	BOOST_CHECK_THROW(Catalog(dir.path, Address), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(ConcurrentLimitsAndSourceIsolation)
{
	Directory dir;
	Catalog catalog(dir.path, Address);
	std::vector<std::future<std::string>> creators;
	for (int index = 0; index < MaxText + 3; ++index)
		creators.push_back(std::async(std::launch::async, [&] {
			try
			{
				return catalog.Create(Plain("SourceA"));
			}
			catch (const Error& error)
			{
				if (error.fault != Fault::MaxOSDs)
					throw;
				return std::string{};
			}
		}));
	std::set<std::string> tokens;
	for (auto& creator : creators)
	{
		auto token = creator.get();
		if (!token.empty())
			BOOST_CHECK(tokens.insert(token).second);
	}
	BOOST_CHECK_EQUAL(tokens.size(), MaxText);
	auto other = catalog.Create(Plain("SourceB"));
	BOOST_CHECK(!tokens.contains(other));
	auto replacement = Plain("SourceB");
	replacement.token = *tokens.begin();
	BOOST_CHECK_EXCEPTION(catalog.Set(replacement, true, true), Error,
												[](const Error& error) { return error.fault == Fault::ConfigModify; });
	auto restart = Catalog(dir.path, Address).Snapshot();
	BOOST_CHECK(*restart == *catalog.Snapshot());
}

BOOST_AUTO_TEST_CASE(FailedPersistenceDoesNotPublish)
{
	Directory dir;
	Catalog catalog(dir.path, Address);
	const auto committed = catalog.Snapshot();
	const auto revision = catalog.ReadSource("SourceA").revision;
	fs::create_directory(dir.path / State);
	BOOST_CHECK_EXCEPTION(catalog.Create(Plain("SourceA"), revision), Error,
												[](const Error& error) { return error.fault == Fault::Persistence; });
	BOOST_CHECK(catalog.Snapshot() == committed);
	BOOST_CHECK_EQUAL(catalog.ReadSource("SourceA").revision, revision);
	fs::remove(dir.path / State);
	const auto token = catalog.Create(Plain("SourceA"));
	BOOST_CHECK_EQUAL(token, "OSD1");
	BOOST_CHECK_EQUAL(Catalog(dir.path, Address).Snapshot()->front().text, "Camera & <label>");
}

BOOST_AUTO_TEST_CASE(SourceRevisionsCoverEveryWriter)
{
	Directory dir;
	Catalog catalog(dir.path, Address);
	const auto initial = catalog.ReadSource("SourceA");
	const auto other = catalog.ReadSource("SourceB");
	const auto token = catalog.Create(Plain("SourceA"));
	const auto created = catalog.ReadSource("SourceA");
	BOOST_CHECK_NE(created.revision, initial.revision);
	BOOST_CHECK_EQUAL(catalog.ReadSource("SourceB").revision, other.revision);
	BOOST_CHECK_EXCEPTION(catalog.Create(Plain("SourceA"), initial.revision), Error,
												[](const Error& error) { return error.fault == Fault::Conflict; });
	BOOST_CHECK_EXCEPTION(catalog.Delete(token, Catalog::SourceRevision{"SourceB", other.revision}), Error,
												[](const Error& error) { return error.fault == Fault::NoConfig; });

	auto overlay = created.overlays.at(0);
	overlay.text = "Updated via SOAP";
	catalog.Set(overlay, true, true);
	BOOST_CHECK_EXCEPTION(catalog.Delete(token, Catalog::SourceRevision{"SourceA", created.revision}), Error,
												[](const Error& error) { return error.fault == Fault::Conflict; });
	const auto updated = catalog.ReadSource("SourceA");
	BOOST_CHECK_EQUAL(updated.overlays.at(0).text, overlay.text);
	catalog.Delete(token, Catalog::SourceRevision{"SourceA", updated.revision});
	const auto deleted = catalog.ReadSource("SourceA");
	BOOST_CHECK(deleted.overlays.empty());
	BOOST_CHECK_NE(deleted.revision, updated.revision);
	BOOST_CHECK_NE(Catalog(dir.path, Address).ReadSource("SourceA").revision, initial.revision);
}
BOOST_AUTO_TEST_SUITE_END()
