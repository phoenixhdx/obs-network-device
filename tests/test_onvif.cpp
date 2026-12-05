#include "core/fisheye-stitcher.hpp"
#include "core/kandao-client.hpp"
#include "core/kandao-panorama-hub.hpp"
#include "core/kandao-discovery.hpp"
#include "core/kandao-app-api.hpp"
#include "core/mdns-browser.hpp"
#include "core/panorama-builder.hpp"
#include "core/panorama-store.hpp"
#include "core/stream-options.hpp"
#include "mcp/mcp-server.hpp"
#include "onvif/onvif-auth.hpp"
#include "onvif/onvif-client.hpp"
#include "onvif/ws-discovery.hpp"

#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QImage>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimeZone>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>

using namespace netdev;

namespace {

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

void testAuth()
{
    const QByteArray rawNonce("0123456789abcdef");
    const QString created = QStringLiteral("2026-11-20T12:00:00Z");
    const QString digest = OnvifAuth::buildPasswordDigest(rawNonce, created, QStringLiteral("secret123"));
    CHECK(digest == QStringLiteral("51Gb1RBkVT1jnvM9IyU9r+DjL64="));

    const QString secXml = OnvifAuth::buildWsSecurityHeader(QStringLiteral("admin&1"), QStringLiteral("p<ass>"), 0);
    CHECK(secXml.contains(QStringLiteral("admin&amp;1")));
    CHECK(secXml.contains(QStringLiteral("<wsse:Password Type=")));
    CHECK(secXml.contains(QStringLiteral("<wsse:Nonce EncodingType=")));
    CHECK(secXml.contains(QStringLiteral("<wsu:Created>")));

    const QString injected = OnvifAuth::injectRtspCredentials(
        QStringLiteral("rtsp://192.168.1.50:554/Streaming/Channels/101"),
        QStringLiteral("admin"),
        QStringLiteral("p@ss:word#1"));
    CHECK(injected == QStringLiteral("rtsp://admin:p%40ss%3Aword%231@192.168.1.50:554/Streaming/Channels/101"));

    // Idempotent when credentials already exist in URL
    const QString already = OnvifAuth::injectRtspCredentials(
        QStringLiteral("rtsp://user1:pass1@192.168.1.50:554/stream1"),
        QStringLiteral("other"),
        QStringLiteral("otherpass"));
    CHECK(already == QStringLiteral("rtsp://user1:pass1@192.168.1.50:554/stream1"));
}

void testWsDiscoveryParser()
{
    const QByteArray hikResponse = R"(<?xml version="1.0" encoding="UTF-8"?>
<env:Envelope xmlns:env="http://www.w3.org/2003/05/soap-envelope"
              xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing"
              xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery">
  <env:Body>
    <d:ProbeMatches>
      <d:ProbeMatch>
        <wsa:EndpointReference>
          <wsa:Address>urn:uuid:11223344-5566-7788-99aa-bbccddeeff00</wsa:Address>
        </wsa:EndpointReference>
        <d:Types>dn:NetworkVideoTransmitter</d:Types>
        <d:Scopes>onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/type/ptz onvif://www.onvif.org/hardware/DS-2DE4225IW-DE onvif://www.onvif.org/name/HIKVISION%20PTZ%20Dome</d:Scopes>
        <d:XAddrs>http://[fe80::1]/onvif/device_service http://192.168.1.64:8080/onvif/device_service</d:XAddrs>
      </d:ProbeMatch>
    </d:ProbeMatches>
  </env:Body>
</env:Envelope>)";

    const QVector<DiscoveredDevice> devs = WsDiscovery::parseProbeMatchXml(hikResponse, QStringLiteral("192.168.1.64"));
    CHECK(devs.size() == 1);
    if (devs.size() == 1) {
        const DiscoveredDevice &d = devs.at(0);
        CHECK(d.ip == QStringLiteral("192.168.1.64"));
        CHECK(d.port == 8080);
        CHECK(d.deviceServiceUrl == QStringLiteral("http://192.168.1.64:8080/onvif/device_service"));
        CHECK(d.name == QStringLiteral("HIKVISION PTZ Dome"));
        CHECK(d.model == QStringLiteral("DS-2DE4225IW-DE"));
        CHECK(d.hasPtz == true);
    }

    const QByteArray genericResponse = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope"
            xmlns:a="http://schemas.xmlsoap.org/ws/2004/08/addressing"
            xmlns:wsd="http://schemas.xmlsoap.org/ws/2005/04/discovery">
  <s:Body>
    <wsd:ProbeMatches>
      <wsd:ProbeMatch>
        <a:EndpointReference>
          <a:Address>urn:uuid:aaaa-bbbb</a:Address>
        </a:EndpointReference>
        <wsd:Scopes>onvif://www.onvif.org/name/Tapo%20C520WS</wsd:Scopes>
        <wsd:XAddrs>http://192.168.1.88:2020/onvif/device_service</wsd:XAddrs>
      </wsd:ProbeMatch>
    </wsd:ProbeMatches>
  </s:Body>
</s:Envelope>)";

    const QVector<DiscoveredDevice> devs2 = WsDiscovery::parseProbeMatchXml(genericResponse);
    CHECK(devs2.size() == 1);
    if (devs2.size() == 1) {
        CHECK(devs2.at(0).port == 2020);
        CHECK(devs2.at(0).name == QStringLiteral("Tapo C520WS"));
        CHECK(devs2.at(0).hasPtz == false);
    }
}

void testSystemDateAndTimeParser()
{
    const QByteArray dtXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope"
            xmlns:tds="http://www.onvif.org/ver10/device/wsdl"
            xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tds:GetSystemDateAndTimeResponse>
      <tds:SystemDateAndTime>
        <tt:UTCDateTime>
          <tt:Time><tt:Hour>12</tt:Hour><tt:Minute>05</tt:Minute><tt:Second>30</tt:Second></tt:Time>
          <tt:Date><tt:Year>2026</tt:Year><tt:Month>11</tt:Month><tt:Day>20</tt:Day></tt:Date>
        </tt:UTCDateTime>
      </tds:SystemDateAndTime>
    </tds:GetSystemDateAndTimeResponse>
  </s:Body>
</s:Envelope>)";

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime localUtc(QDate(2026, 11, 20), QTime(12, 0, 0), QTimeZone::utc());
#else
    const QDateTime localUtc(QDate(2026, 11, 20), QTime(12, 0, 0), Qt::UTC);
#endif
    qint64 offset = 0;
    CHECK(OnvifClient::parseSystemDateAndTime(dtXml, offset, localUtc));
    CHECK(offset == 330);
}

void testDeviceInfoServicesCapabilities()
{
    const QByteArray infoXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tds="http://www.onvif.org/ver10/device/wsdl">
  <s:Body>
    <tds:GetDeviceInformationResponse>
      <tds:Manufacturer>Dahua</tds:Manufacturer>
      <tds:Model>IPC-HDW2431T</tds:Model>
      <tds:FirmwareVersion>2.820.0000</tds:FirmwareVersion>
      <tds:SerialNumber>SN123456</tds:SerialNumber>
    </tds:GetDeviceInformationResponse>
  </s:Body>
</s:Envelope>)";

    DiscoveredDevice dev;
    CHECK(OnvifClient::parseDeviceInformation(infoXml, dev));
    CHECK(dev.manufacturer == QStringLiteral("Dahua"));
    CHECK(dev.model == QStringLiteral("IPC-HDW2431T"));
    CHECK(dev.firmwareVersion == QStringLiteral("2.820.0000"));
    CHECK(dev.serialNumber == QStringLiteral("SN123456"));
    CHECK(dev.name == QStringLiteral("Dahua IPC-HDW2431T"));

    const QByteArray servicesXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tds="http://www.onvif.org/ver10/device/wsdl">
  <s:Body>
    <tds:GetServicesResponse>
      <tds:Service>
        <tds:Namespace>http://www.onvif.org/ver10/media/wsdl</tds:Namespace>
        <tds:XAddr>http://192.168.1.50/onvif/media_service</tds:XAddr>
      </tds:Service>
      <tds:Service>
        <tds:Namespace>http://www.onvif.org/ver20/media/wsdl</tds:Namespace>
        <tds:XAddr>http://192.168.1.50/onvif/media2_service</tds:XAddr>
      </tds:Service>
      <tds:Service>
        <tds:Namespace>http://www.onvif.org/ver20/ptz/wsdl</tds:Namespace>
        <tds:XAddr>http://192.168.1.50/onvif/ptz_service</tds:XAddr>
      </tds:Service>
    </tds:GetServicesResponse>
  </s:Body>
</s:Envelope>)";

    QString m1, m2, ptz;
    CHECK(OnvifClient::parseServices(servicesXml, m1, m2, ptz));
    CHECK(m1 == QStringLiteral("http://192.168.1.50/onvif/media_service"));
    CHECK(m2 == QStringLiteral("http://192.168.1.50/onvif/media2_service"));
    CHECK(ptz == QStringLiteral("http://192.168.1.50/onvif/ptz_service"));

    const QByteArray capXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tds="http://www.onvif.org/ver10/device/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tds:GetCapabilitiesResponse>
      <tds:Capabilities>
        <tt:Media><tt:XAddr>http://192.168.1.77:8899/onvif/media</tt:XAddr></tt:Media>
        <tt:PTZ><tt:XAddr>http://192.168.1.77:8899/onvif/ptz</tt:XAddr></tt:PTZ>
      </tds:Capabilities>
    </tds:GetCapabilitiesResponse>
  </s:Body>
</s:Envelope>)";

    QString capMedia, capPtz;
    CHECK(OnvifClient::parseCapabilities(capXml, capMedia, capPtz));
    CHECK(capMedia == QStringLiteral("http://192.168.1.77:8899/onvif/media"));
    CHECK(capPtz == QStringLiteral("http://192.168.1.77:8899/onvif/ptz"));
}

void testProfilesUrisPresetsAndFaults()
{
    const QByteArray m1Xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:trt="http://www.onvif.org/ver10/media/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <trt:GetProfilesResponse>
      <trt:Profiles token="Profile_1" fixed="true">
        <tt:Name>MainStream</tt:Name>
        <tt:VideoSourceConfiguration token="VSC_1"><tt:Name>VideoSrc</tt:Name></tt:VideoSourceConfiguration>
        <tt:AudioSourceConfiguration token="ASC_1"><tt:Name>MicIn</tt:Name></tt:AudioSourceConfiguration>
        <tt:VideoEncoderConfiguration token="VEC_1">
          <tt:Name>H264_1080p</tt:Name>
          <tt:Encoding>H264</tt:Encoding>
          <tt:Resolution><tt:Width>1920</tt:Width><tt:Height>1080</tt:Height></tt:Resolution>
          <tt:RateControl><tt:FrameRateLimit>30</tt:FrameRateLimit></tt:RateControl>
        </tt:VideoEncoderConfiguration>
        <tt:PTZConfiguration token="PTZ_1">
          <tt:NodeToken>PTZNode_1</tt:NodeToken>
        </tt:PTZConfiguration>
      </trt:Profiles>
    </trt:GetProfilesResponse>
  </s:Body>
</s:Envelope>)";

    const QVector<MediaProfile> m1 = OnvifClient::parseProfilesMedia1(m1Xml);
    CHECK(m1.size() == 1);
    if (m1.size() == 1) {
        CHECK(m1.at(0).token == QStringLiteral("Profile_1"));
        CHECK(m1.at(0).name == QStringLiteral("MainStream"));
        CHECK(m1.at(0).videoEncoding == QStringLiteral("H264"));
        CHECK(m1.at(0).width == 1920);
        CHECK(m1.at(0).height == 1080);
        CHECK(m1.at(0).fps == 30.0);
        CHECK(m1.at(0).hasAudio == true);
        CHECK(m1.at(0).hasPtz == true);
        CHECK(m1.at(0).ptzToken == QStringLiteral("PTZNode_1"));
        CHECK(m1.at(0).isMedia2 == false);
    }

    const QByteArray m2Xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tr2="http://www.onvif.org/ver20/media/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tr2:GetProfilesResponse>
      <tr2:Profiles token="Profile_2">
        <tr2:Name>SubStream_HEVC</tr2:Name>
        <tr2:Configurations>
          <tr2:VideoEncoder>
            <tt:Name>HEVC_Enc</tt:Name>
            <tt:Encoding>H265</tt:Encoding>
            <tt:Resolution><tt:Width>1280</tt:Width><tt:Height>720</tt:Height></tt:Resolution>
            <tt:RateControl><tt:FrameRateLimit>15</tt:FrameRateLimit></tt:RateControl>
          </tr2:VideoEncoder>
        </tr2:Configurations>
      </tr2:Profiles>
    </tr2:GetProfilesResponse>
  </s:Body>
</s:Envelope>)";

    const QVector<MediaProfile> m2 = OnvifClient::parseProfilesMedia2(m2Xml);
    CHECK(m2.size() == 1);
    if (m2.size() == 1) {
        CHECK(m2.at(0).token == QStringLiteral("Profile_2"));
        CHECK(m2.at(0).name == QStringLiteral("SubStream_HEVC"));
        CHECK(m2.at(0).videoEncoding == QStringLiteral("H265"));
        CHECK(m2.at(0).width == 1280);
        CHECK(m2.at(0).height == 720);
        CHECK(m2.at(0).fps == 15.0);
        CHECK(m2.at(0).hasAudio == false);
        CHECK(m2.at(0).isMedia2 == true);
    }

    const QByteArray streamUriXml = R"(
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:trt="http://www.onvif.org/ver10/media/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <trt:GetStreamUriResponse>
      <trt:MediaUri><tt:Uri>rtsp://192.168.1.50:554/stream1</tt:Uri></trt:MediaUri>
    </trt:GetStreamUriResponse>
  </s:Body>
</s:Envelope>)";
    CHECK(OnvifClient::parseStreamUri(streamUriXml) == QStringLiteral("rtsp://192.168.1.50:554/stream1"));

    const QByteArray snapUriXml = R"(
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tr2="http://www.onvif.org/ver20/media/wsdl">
  <s:Body>
    <tr2:GetSnapshotUriResponse>
      <tr2:Uri>http://192.168.1.50/onvif-http/snapshot?Profile_1</tr2:Uri>
    </tr2:GetSnapshotUriResponse>
  </s:Body>
</s:Envelope>)";
    CHECK(OnvifClient::parseSnapshotUri(snapUriXml) == QStringLiteral("http://192.168.1.50/onvif-http/snapshot?Profile_1"));

    const QByteArray presetsXml = R"(
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tptz="http://www.onvif.org/ver20/ptz/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tptz:GetPresetsResponse>
      <tptz:Preset token="1"><tt:Name>Entrada</tt:Name></tptz:Preset>
      <tptz:Preset token="2"><tt:Name>Escritorio</tt:Name></tptz:Preset>
    </tptz:GetPresetsResponse>
  </s:Body>
</s:Envelope>)";
    const QVector<PtzPreset> presets = OnvifClient::parsePresets(presetsXml);
    CHECK(presets.size() == 2);
    if (presets.size() == 2) {
        CHECK(presets.at(0).token == QStringLiteral("1"));
        CHECK(presets.at(0).name == QStringLiteral("Entrada"));
        CHECK(presets.at(1).token == QStringLiteral("2"));
        CHECK(presets.at(1).name == QStringLiteral("Escritorio"));
    }

    const QByteArray soap12AuthFault = R"(<s:Envelope><s:Body><s:Fault><s:Code><s:Subcode><s:Value>ter:NotAuthorized</s:Value></s:Subcode></s:Code></s:Fault></s:Body></s:Envelope>)";
    const QByteArray soap11AuthFault = R"(<SOAP-ENV:Envelope><SOAP-ENV:Body><SOAP-ENV:Fault><faultcode>wsse:FailedAuthentication</faultcode></SOAP-ENV:Fault></SOAP-ENV:Body></SOAP-ENV:Envelope>)";
    const QByteArray nonAuthFault = R"(<s:Envelope><s:Body><s:Fault><s:Code><s:Subcode><s:Value>ter:ActionNotSupported</s:Value></s:Subcode></s:Code></s:Fault></s:Body></s:Envelope>)";

    CHECK(OnvifClient::isAuthFault(QByteArray(), 401));
    CHECK(OnvifClient::isAuthFault(soap12AuthFault, 400));
    CHECK(OnvifClient::isAuthFault(soap11AuthFault, 500));
    CHECK(!OnvifClient::isAuthFault(nonAuthFault, 500));
}

void testPtzStatusLimitsAndKeys()
{
    const QByteArray statusXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tptz="http://www.onvif.org/ver20/ptz/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tptz:GetStatusResponse>
      <tptz:PTZStatus>
        <tt:Position>
          <tt:PanTilt x="0.325" y="-0.15" space="http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace"/>
          <tt:Zoom x="0.4" space="http://www.onvif.org/ver10/tptz/ZoomSpaces/PositionGenericSpace"/>
        </tt:Position>
        <tt:MoveStatus>
          <tt:PanTilt>MOVING</tt:PanTilt>
          <tt:Zoom>IDLE</tt:Zoom>
        </tt:MoveStatus>
      </tptz:PTZStatus>
    </tptz:GetStatusResponse>
  </s:Body>
</s:Envelope>)";

    const PtzStatus st = OnvifClient::parsePtzStatus(statusXml);
    CHECK(st.valid);
    CHECK(st.position.hasPanTilt);
    CHECK(st.position.hasZoom);
    CHECK(std::abs(st.position.pan - 0.325) < 1e-6);
    CHECK(std::abs(st.position.tilt - (-0.15)) < 1e-6);
    CHECK(std::abs(st.position.zoom - 0.4) < 1e-6);
    CHECK(st.panTiltMoving == true);
    CHECK(st.zoomMoving == false);

    const QByteArray limitsXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tptz="http://www.onvif.org/ver20/ptz/wsdl" xmlns:tt="http://www.onvif.org/ver10/schema">
  <s:Body>
    <tptz:GetConfigurationsResponse>
      <tptz:PTZConfiguration token="PTZCfg_1">
        <tt:PanTiltLimits>
          <tt:Range>
            <tt:XRange><tt:Min>-0.9</tt:Min><tt:Max>0.9</tt:Max></tt:XRange>
            <tt:YRange><tt:Min>-0.6</tt:Min><tt:Max>0.75</tt:Max></tt:YRange>
          </tt:Range>
        </tt:PanTiltLimits>
        <tt:ZoomLimits>
          <tt:Range>
            <tt:XRange><tt:Min>0.0</tt:Min><tt:Max>1.0</tt:Max></tt:XRange>
          </tt:Range>
        </tt:ZoomLimits>
      </tptz:PTZConfiguration>
    </tptz:GetConfigurationsResponse>
  </s:Body>
</s:Envelope>)";

    const PtzLimits lim = OnvifClient::parsePtzLimits(limitsXml);
    CHECK(lim.hasLimits);
    CHECK(std::abs(lim.panMin - (-0.9)) < 1e-6);
    CHECK(std::abs(lim.panMax - 0.9) < 1e-6);
    CHECK(std::abs(lim.tiltMin - (-0.6)) < 1e-6);
    CHECK(std::abs(lim.tiltMax - 0.75) < 1e-6);
    CHECK(std::abs(lim.zoomMin - 0.0) < 1e-6);
    CHECK(std::abs(lim.zoomMax - 1.0) < 1e-6);

    const QString k1 = computeCameraStorageKey(
        QStringLiteral("Polycom"), QStringLiteral("MPTZ-9"), QStringLiteral("SN:AB-123"),
        QStringLiteral("http://192.168.1.96/onvif/device_service"),
        QStringLiteral("http://192.168.1.96/onvif/ptz_service"),
        QStringLiteral("Polycom MPTZ-9"));
    CHECK(k1 == QStringLiteral("serial_polycom_mptz-9_sn_ab-123"));

    const QString kFb = computeCameraStorageKey(
        QStringLiteral("Polycom"), QStringLiteral("MPTZ-9"), QString(),
        QStringLiteral("http://192.168.1.96/onvif/device_service"),
        QStringLiteral("http://192.168.1.96/onvif/ptz_service"),
        QStringLiteral("Polycom MPTZ-9"));
    CHECK(kFb == QStringLiteral("host_192_168_1_96_80_polycom_mptz-9"));
}

void testPanoramaBuilderMapperAndStore()
{
    // Build synthetic textured 960x540 master scene and crop a 3x2 overlapping grid
    // Master size = 960x540, tile size = 480x270, stepX = 240 (50% overlap), stepY = 180 (33% overlap)
    // Wait: 480 + 2*240 = 960; 270 + 180 = 450
    QImage master(960, 450, QImage::Format_RGB32);
    master.fill(QColor(25, 35, 50));
    {
        QPainter painter(&master);
        for (int gx = 0; gx < 960; gx += 48) {
            for (int gy = 0; gy < 450; gy += 45) {
                const int r = (gx * 211 + gy * 37) % 200 + 30;
                const int g = (gx * 53 + gy * 149) % 200 + 30;
                const int b = (gx * 97 + gy * 73) % 200 + 30;
                painter.fillRect(gx + 2, gy + 2, 42, 39, QColor(r, g, b));
                painter.setPen(Qt::white);
                painter.drawLine(gx, gy, gx + 47, gy + 44);
            }
        }
    }

    PanoramaScanSettings scanSettings;
    scanSettings.cols = 3;
    scanSettings.rows = 2;
    scanSettings.panMin = -0.8;
    scanSettings.panMax = 0.8;
    scanSettings.tiltMin = -0.3;
    scanSettings.tiltMax = 0.5;

    QVector<CapturedTile> tiles;
    for (int r = 0; r < 2; ++r) {
        const double tilt = (r == 0) ? 0.5 : -0.3;
        for (int c = 0; c < 3; ++c) {
            const double pan = -0.8 + static_cast<double>(c) * 0.8;
            CapturedTile ct;
            ct.col = c;
            ct.row = r;
            ct.pan = pan;
            ct.tilt = tilt;
            ct.image = master.copy(c * 240, r * 180, 480, 270);
            tiles.push_back(ct);
        }
    }

    const PanoramaBuildResult built = PanoramaBuilder::build(tiles, scanSettings);
    CHECK(built.ok);
    CHECK(!built.image.isNull());
    // Must detect significant overlap -> stitched width strictly less than un-overlapped 3 * 480 = 1440
    CHECK(built.image.width() >= 920 && built.image.width() <= 1010);
    CHECK(built.image.height() >= 415 && built.image.height() <= 490);
    CHECK(built.meta.tiles.size() == 6);

    // Round-trip interior point via PanoramaMapper
    double panOut = 0.0, tiltOut = 0.0;
    const double testPx = 0.37 * built.meta.width;
    const double testPy = 0.42 * built.meta.height;
    CHECK(PanoramaMapper::pixelToPanTilt(built.meta, testPx, testPy, panOut, tiltOut));

    double pxBack = 0.0, pyBack = 0.0;
    CHECK(PanoramaMapper::panTiltToPixel(built.meta, panOut, tiltOut, pxBack, pyBack));
    CHECK(std::abs(pxBack - testPx) < 1.5);
    CHECK(std::abs(pyBack - testPy) < 1.5);

    // Check inverted Pan + Tilt mapping direction
    PanoramaMeta invMeta = built.meta;
    invMeta.invertPan = true;
    invMeta.invertTilt = true;
    for (PanoramaTileMeta &t : invMeta.tiles) {
        t.pan = -t.pan;
        t.tilt = 0.2 - t.tilt;
    }
    invMeta.panMin = -0.8;
    invMeta.panMax = 0.8;
    invMeta.tiltMin = -0.3;
    invMeta.tiltMax = 0.5;
    double invPanLeft = 0.0, invPanRight = 0.0, tmpTilt = 0.0;
    CHECK(PanoramaMapper::pixelToPanTilt(invMeta, invMeta.width * 0.15, invMeta.height * 0.5, invPanLeft, tmpTilt));
    CHECK(PanoramaMapper::pixelToPanTilt(invMeta, invMeta.width * 0.85, invMeta.height * 0.5, invPanRight, tmpTilt));
    CHECK(invPanLeft > invPanRight);

    // Storage round-trip including fallbackHostKey resolution
    QTemporaryDir tmpDir;
    CHECK(tmpDir.isValid());
    PanoramaStore store(tmpDir.path());

    CameraPtzProfile prof;
    prof.cameraKey = computeCameraStorageKey(
        QString(), QString(), QString(),
        QStringLiteral("http://192.168.1.96/onvif/device_service"),
        QStringLiteral("http://192.168.1.96/onvif/ptz_service"),
        QStringLiteral("Polycom MPTZ-9"));
    prof.cameraName = QStringLiteral("Polycom MPTZ-9");
    prof.invertPan = true;
    CHECK(store.savePanorama(prof, built.image, built.meta));

    SavedPtzPreset sp;
    sp.id = QStringLiteral("preset_test_1");
    sp.name = QStringLiteral("Pizarron");
    sp.hasPosition = true;
    sp.pan = 0.25;
    sp.tilt = 0.10;
    sp.zoom = 0.35;
    sp.thumbnailFile = store.savePresetThumbnail(prof.cameraKey, sp.id, tiles.first().image);
    CHECK(!sp.thumbnailFile.isEmpty());
    prof.savedPresets.push_back(sp);
    CHECK(store.saveProfile(prof));

    CameraPtzProfile loaded;
    QImage loadedPano;
    // Query with a serial key that doesn't exist yet -> should resolve via fallbackHostKey!
    CHECK(store.loadProfile(QStringLiteral("serial_polycom_mptz-9_sn999"),
                            prof.cameraKey, loaded, loadedPano));
    CHECK(loaded.cameraName == QStringLiteral("Polycom MPTZ-9"));
    CHECK(loaded.invertPan == true);
    CHECK(!loadedPano.isNull());
    CHECK(loaded.panorama.isValid());
    CHECK(loaded.savedPresets.size() == 1);
    CHECK(loaded.savedPresets.at(0).name == QStringLiteral("Pizarron"));
    CHECK(!store.loadPresetThumbnail(loaded.cameraKey, loaded.savedPresets.at(0).thumbnailFile).isNull());
}

void testStreamOptionsAndProfilesSerialization()
{
    MediaProfile h264;
    h264.token = QStringLiteral("Profile_cam_main");
    h264.name = QStringLiteral("cam/main");
    h264.videoEncoding = QStringLiteral("H264");
    h264.audioEncoding = QStringLiteral("G711");
    h264.width = 1920;
    h264.height = 1080;
    h264.fps = 30.0;
    h264.hasAudio = true;
    h264.hasPtz = true;
    h264.rtspUri = QStringLiteral("rtsp://192.168.1.96/cam/main?audio=pcmu");
    h264.media2RtspUri = QStringLiteral("rtsp://192.168.1.96/cam/main?audio=opus");
    h264.snapshotUri = QStringLiteral("http://192.168.1.96/onvif/snapshot.jpg?profile=Profile_cam_main");

    MediaProfile mjpeg;
    mjpeg.token = QStringLiteral("Profile_cam_mjpeg");
    mjpeg.name = QStringLiteral("cam/mjpeg");
    mjpeg.videoEncoding = QStringLiteral("JPEG");
    mjpeg.width = 1280;
    mjpeg.height = 720;
    mjpeg.fps = 30.0;
    mjpeg.hasAudio = false;
    mjpeg.hasPtz = true;
    mjpeg.rtspUri = QStringLiteral("rtsp://192.168.1.96/cam/mjpeg");
    mjpeg.httpUri = QStringLiteral("http://192.168.1.96/cam/mjpeg");
    mjpeg.snapshotUri = QStringLiteral("http://192.168.1.96/onvif/snapshot.jpg?profile=Profile_cam_mjpeg");

    const QVector<MediaProfile> orig{h264, mjpeg};
    const QString json = serializeMediaProfiles(orig);
    const QVector<MediaProfile> roundTrip = deserializeMediaProfiles(json);
    CHECK(roundTrip.size() == 2);
    CHECK(roundTrip.at(0).token == h264.token);
    CHECK(roundTrip.at(0).audioEncoding == QStringLiteral("G711"));
    CHECK(roundTrip.at(0).media2RtspUri == h264.media2RtspUri);
    CHECK(roundTrip.at(1).httpUri == mjpeg.httpUri);
    CHECK(roundTrip.at(1).snapshotUri == mjpeg.snapshotUri);

    const QVector<StreamOptionEntry> opts = buildSelectableStreamOptions(roundTrip);
    CHECK(opts.size() == 6); // rtsp + rtsp2 + snap for h264; rtsp + http + snap for mjpeg

    SourceConfig cfg;
    cfg.username = QStringLiteral("admin");
    cfg.password = QStringLiteral("pw");
    cfg.profileToken = QStringLiteral("Profile_cam_mjpeg");
    cfg.rtspUri = mjpeg.httpUri;
    cfg.snapshotUri = mjpeg.snapshotUri;
    cfg.rtspTransport = QStringLiteral("http_mjpeg");
    CHECK(findMatchingStreamOptionId(opts, cfg) == QStringLiteral("http::Profile_cam_mjpeg"));

    cfg.rtspTransport = QStringLiteral("http_snapshot");
    CHECK(findMatchingStreamOptionId(opts, cfg) == QStringLiteral("snapshot::Profile_cam_mjpeg"));

    ResolvedStreamParams snapParams = buildResolvedStreamParams(cfg);
    CHECK(snapParams.useHttpSnapshot == true);
    CHECK(snapParams.effectiveUri == mjpeg.snapshotUri);

    cfg.rtspUri = h264.rtspUri;
    cfg.rtspTransport = QStringLiteral("udp");
    cfg.latencyMode = QStringLiteral("zero");
    cfg.enableAudio = false;
    cfg.extraFfmpegOptions = QStringLiteral("rtbufsize=1024");
    ResolvedStreamParams pZero = buildResolvedStreamParams(cfg);
    CHECK(!pZero.useHttpSnapshot);
    CHECK(pZero.bufferingMb == 0);
    CHECK(pZero.asyncUnbuffered && pZero.asyncDecoupled);
    CHECK(pZero.ffmpegOptions.contains(QStringLiteral("rtsp_transport=udp")));
    CHECK(pZero.ffmpegOptions.contains(QStringLiteral("allowed_media_types=video")));
    CHECK(pZero.ffmpegOptions.contains(QStringLiteral("analyzeduration=0")));
    CHECK(pZero.ffmpegOptions.contains(QStringLiteral("rtbufsize=1024")));

    for (const QString &tr : {QStringLiteral("tcp"), QStringLiteral("udp_multicast"),
                              QStringLiteral("http"), QStringLiteral("auto")}) {
        cfg.rtspTransport = tr;
        cfg.latencyMode = QStringLiteral("balanced");
        cfg.bufferingMb = 2;
        cfg.enableAudio = true;
        ResolvedStreamParams p = buildResolvedStreamParams(cfg);
        CHECK(!p.useHttpSnapshot);
        CHECK(p.bufferingMb == 2);
        CHECK(!p.ffmpegOptions.contains(QStringLiteral("allowed_media_types=video")));
        if (tr != QStringLiteral("auto")) {
            CHECK(p.ffmpegOptions.contains(QStringLiteral("rtsp_transport=%1").arg(tr)));
        }
    }

    cfg.rtspTransport = QStringLiteral("tcp");
    cfg.latencyMode = QStringLiteral("standard");
    ResolvedStreamParams pStd = buildResolvedStreamParams(cfg);
    CHECK(!pStd.asyncUnbuffered);
    CHECK(!pStd.asyncDecoupled);

    cfg.rtspUri = mjpeg.httpUri;
    cfg.rtspTransport = QStringLiteral("http_mjpeg");
    cfg.inputFormat = QStringLiteral("mpjpeg");
    ResolvedStreamParams pHttp = buildResolvedStreamParams(cfg);
    CHECK(pHttp.inputFormat == QStringLiteral("mpjpeg"));
    CHECK(pHttp.ffmpegOptions.contains(QStringLiteral("reconnect=1")));
}

void testPanoramaAreaZoomMapping()
{
    PanoramaMeta meta;
    meta.width = 960;
    meta.height = 540;
    meta.cols = 2;
    meta.rows = 2;
    meta.panMin = -0.8;
    meta.panMax = 0.8;
    meta.tiltMin = -0.4;
    meta.tiltMax = 0.4;
    meta.scanZoom = 0.1;

    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 2; ++c) {
            PanoramaTileMeta t;
            t.col = c;
            t.row = r;
            t.pan = (c == 0) ? -0.4 : 0.4;
            t.tilt = (r == 0) ? 0.2 : -0.2;
            t.centerX = (c == 0) ? 240.0 : 720.0;
            t.centerY = (r == 0) ? 135.0 : 405.0;
            t.tileW = 480.0;
            t.tileH = 270.0;
            meta.tiles.push_back(t);
        }
    }

    double pan = 0.0, tilt = 0.0, zoom = 0.0;
    // Box matching exactly 1 tile -> zoom stays at scanZoom
    CHECK(PanoramaMapper::rectToPanTiltZoom(meta, QRectF(0.0, 0.0, 480.0, 270.0), pan, tilt, zoom, 12.0));
    CHECK(std::abs(zoom - 0.1) < 1e-4);

    // Box half the tile size (2x closer) -> magnification ≈ 2.0
    CHECK(PanoramaMapper::rectToPanTiltZoom(meta, QRectF(120.0, 67.5, 240.0, 135.0), pan, tilt, zoom, 12.0));
    const double mag2 = PanoramaMapper::zoomToMagnification(zoom, meta.scanZoom, 12.0);
    CHECK(std::abs(mag2 - 2.0) < 1e-3);

    // Oversized box -> safely clamped to >= 0.0
    CHECK(PanoramaMapper::rectToPanTiltZoom(meta, QRectF(0.0, 0.0, 960.0, 540.0), pan, tilt, zoom, 12.0));
    CHECK(zoom >= 0.0 && zoom <= 1.0);

    // Inverted Pan/Tilt axes preserve direction
    PanoramaMeta inv = meta;
    inv.invertPan = true;
    inv.invertTilt = true;
    for (PanoramaTileMeta &t : inv.tiles) {
        t.pan = -t.pan;
        t.tilt = -t.tilt;
    }
    double panLeft = 0.0, panRight = 0.0, tTmp = 0.0, zTmp = 0.0;
    CHECK(PanoramaMapper::rectToPanTiltZoom(inv, QRectF(60.0, 100.0, 120.0, 80.0), panLeft, tTmp, zTmp, 12.0));
    CHECK(PanoramaMapper::rectToPanTiltZoom(inv, QRectF(720.0, 100.0, 120.0, 80.0), panRight, tTmp, zTmp, 12.0));
    CHECK(panLeft > panRight);

    // PanoramaStore persistence of maxOpticalZoom
    QTemporaryDir tmpDir;
    CHECK(tmpDir.isValid());
    PanoramaStore store(tmpDir.path());
    CameraPtzProfile prof;
    prof.cameraKey = QStringLiteral("zoom_cal_test");
    prof.maxOpticalZoom = 20.0;
    CHECK(store.saveProfile(prof));
    CameraPtzProfile loaded;
    QImage dummy;
    CHECK(store.loadProfile(prof.cameraKey, QString(), loaded, dummy));
    CHECK(std::abs(loaded.maxOpticalZoom - 20.0) < 1e-6);

    // Real Polycom MPTZ-9 geometry regression checks (wide panorama extending well beyond tile centers)
    PanoramaMeta mptz;
    mptz.width = 1537;
    mptz.height = 430;
    mptz.cols = 5;
    mptz.rows = 3;
    mptz.panMin = -0.85;
    mptz.panMax = 0.85;
    mptz.tiltMin = -0.45;
    mptz.tiltMax = 0.452;
    mptz.scanZoom = 0.0;
    const double colPans[5] = {-0.849, -0.427, -0.001, 0.423, 0.846};
    const double colXs[5] = {243.0, 508.0, 772.0, 1026.0, 1295.0};
    const double rowTilts[3] = {0.452, 0.0, -0.448};
    const double rowYs[3] = {141.0, 216.0, 290.0};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 5; ++c) {
            PanoramaTileMeta t;
            t.col = c;
            t.row = r;
            t.pan = colPans[c];
            t.tilt = rowTilts[r];
            t.centerX = colXs[c];
            t.centerY = rowYs[r];
            t.tileW = 480.0;
            t.tileH = 270.0;
            mptz.tiles.push_back(t);
        }
    }

    // 1) Click/drag above row 0 extrapolates > 0.80 instead of clamping at 0.452
    double tAbove = 0.0;
    CHECK(PanoramaMapper::pixelToPanTilt(mptz, 772.0, 65.0, pan, tAbove));
    CHECK(tAbove > 0.80);

    // 2) Preset "cara jorge" (0.011, 0.96) maps above row 0 and round-trips accurately
    double pxJ = 0.0, pyJ = 0.0;
    CHECK(PanoramaMapper::panTiltToPixel(mptz, 0.011, 0.96, pxJ, pyJ));
    CHECK(pyJ < 80.0);
    double panJ = 0.0, tiltJ = 0.0;
    CHECK(PanoramaMapper::pixelToPanTilt(mptz, pxJ, pyJ, panJ, tiltJ));
    CHECK(std::abs(panJ - 0.011) < 0.01);
    CHECK(std::abs(tiltJ - 0.96) < 0.01);

    // 3) Click below row 2 extrapolates < -0.80 and round-trips accurately
    double pBelow = 0.0, tBelow = 0.0;
    CHECK(PanoramaMapper::pixelToPanTilt(mptz, 772.0, 365.0, pBelow, tBelow));
    CHECK(tBelow < -0.80);
    double pxB = 0.0, pyB = 0.0;
    CHECK(PanoramaMapper::panTiltToPixel(mptz, pBelow, tBelow, pxB, pyB));
    CHECK(std::abs(pxB - 772.0) < 1.5);
    CHECK(std::abs(pyB - 365.0) < 1.5);

    // 4) Synthetic 1x2 vertical stitch with 20% step (54px on 270px tiles) isn't inflated to 28%
    QImage vMaster(480, 324, QImage::Format_RGB32);
    QPainter vPainter(&vMaster);
    for (int gy = 0; gy < 324; gy += 27) {
        for (int gx = 0; gx < 480; gx += 40) {
            const int r = (gx * 37 + gy * 17) % 200 + 30;
            const int g = (gx * 73 + gy * 89) % 200 + 30;
            const int b = (gx * 19 + gy * 131) % 200 + 30;
            vPainter.fillRect(gx + 1, gy + 1, 37, 24, QColor(r, g, b));
            vPainter.setPen(Qt::white);
            vPainter.drawLine(gx, gy, gx + 39, gy + 26);
        }
    }
    PanoramaScanSettings vCfg;
    vCfg.cols = 1;
    vCfg.rows = 2;
    vCfg.panMin = 0.0;
    vCfg.panMax = 0.0;
    vCfg.tiltMin = -0.45;
    vCfg.tiltMax = 0.45;
    QVector<CapturedTile> vTiles;
    CapturedTile vt0{0, 0, 0.0, 0.45, vMaster.copy(0, 0, 480, 270)};
    CapturedTile vt1{0, 1, 0.0, -0.45, vMaster.copy(0, 54, 480, 270)};
    vTiles.push_back(vt0);
    vTiles.push_back(vt1);
    const PanoramaBuildResult vRes = PanoramaBuilder::build(vTiles, vCfg);
    CHECK(vRes.ok);
    CHECK(vRes.image.height() < 335);
}

void testFisheyeStitcherAndKandaoClient()
{
    QImage lens1(320, 240, QImage::Format_RGB32);
    lens1.fill(QColor(220, 40, 40));
    QImage lens2(320, 240, QImage::Format_RGB32);
    lens2.fill(QColor(40, 80, 220));

    FisheyeCalibration cal;
    cal.outWidth = 640;
    cal.outHeight = 160;
    cal.cropTop = 0.25;
    cal.cropBottom = 0.25;
    cal.fovDeg = 190.0;
    cal.blendDeg = 12.0;

    FisheyeStitcher stitcher;
    stitcher.setCalibration(cal);
    const QImage pano = stitcher.stitch(lens1, lens2);
    CHECK(!pano.isNull());
    CHECK(pano.width() == 640);
    CHECK(pano.height() == 160);

    const QColor centerColor(pano.pixel(320, 80));
    CHECK(centerColor.red() > 180 && centerColor.blue() < 80);
    const QColor edgeColor(pano.pixel(4, 80));
    CHECK(edgeColor.blue() > 180 && edgeColor.red() < 80);

    CHECK(std::abs(stitcher.normXToAngleDeg(stitcher.angleDegToNormX(135.0)) - 135.0) < 1e-6);

    KandaoClient client;
    KandaoSettings ks;
    ks.assistMode = KandaoAssistMode::Auto;
    ks.holdMs = 500;
    ks.cooldownMs = 2000;
    ks.zones.clear();
    ks.zones.append({QStringLiteral("z_front"), QStringLiteral("Frente"), 340.0, 20.0, QStringLiteral("camA"), QStringLiteral("p1")});
    ks.zones.append({QStringLiteral("z_right"), QStringLiteral("Derecha"), 80.0, 140.0, QStringLiteral("camB"), QStringLiteral("p2")});
    client.setSettings(ks);

    CHECK(client.findZoneIndexForAngle(355.0) == 0);
    CHECK(client.findZoneIndexForAngle(10.0) == 0);
    CHECK(client.findZoneIndexForAngle(110.0) == 1);
    CHECK(client.findZoneIndexForAngle(220.0) == -1);

    int triggers = 0;
    QString lastTriggeredZone;
    QObject::connect(&client, &KandaoClient::zoneTriggered, [&](const KandaoAudioZone &z) {
        ++triggers;
        lastTriggeredZone = z.id;
    });

    client.evaluateAudioAngle(110.0, true, 0.9, 1000);
    CHECK(triggers == 0);
    client.evaluateAudioAngle(112.0, true, 0.9, 1300);
    CHECK(triggers == 0);
    client.evaluateAudioAngle(115.0, true, 0.9, 1600);
    CHECK(triggers == 1);
    CHECK(lastTriggeredZone == QStringLiteral("z_right"));

    client.evaluateAudioAngle(5.0, true, 0.9, 2200);
    client.evaluateAudioAngle(5.0, true, 0.9, 2800);
    CHECK(triggers == 1);
    client.evaluateAudioAngle(5.0, true, 0.9, 3700);
    CHECK(triggers == 2);
    CHECK(lastTriggeredZone == QStringLiteral("z_front"));

    double parsedAngle = 0.0;
    bool parsedSpeaking = false;
    double parsedLevel = 0.0;
    const QJsonDocument sseDoc = QJsonDocument::fromJson(
        R"({"type":"AUDIO_DOA","data":{"angle":142.5,"speaking":true,"level":0.85}})");
    CHECK(KandaoClient::parseDoaFromSseJson(sseDoc.object(), parsedAngle, parsedSpeaking, parsedLevel));
    CHECK(std::abs(parsedAngle - 142.5) < 1e-6);
    CHECK(parsedSpeaking);
    CHECK(std::abs(parsedLevel - 0.85) < 1e-6);
}

void testKandaoPanoramaHub()
{
    KandaoPanoramaHub &hub = KandaoPanoramaHub::instance();
    CHECK(hub.thread() == QCoreApplication::instance()->thread());

    // Subscribers get every panorama; the last one is kept for a source that shows later.
    int received = 0;
    QSize lastSize;
    const int id = hub.subscribe([&](const QImage &img) {
        ++received;
        lastSize = img.size();
    });
    const uint64_t before = hub.panoramaCount();
    hub.publish(QImage()); // ignored
    QImage pano(256, 72, QImage::Format_RGB32);
    pano.fill(Qt::darkGreen);
    hub.publish(pano);
    CHECK(received == 1);
    CHECK(lastSize == QSize(256, 72));
    CHECK(hub.panoramaCount() == before + 1);
    CHECK(hub.lastPanorama().size() == QSize(256, 72));
    hub.unsubscribe(id);
    hub.publish(pano);
    CHECK(received == 1);

    // Demand: counted per showing source; the signal fires only on 0 <-> 1, queued.
    QVector<bool> changes;
    QObject ctx;
    QObject::connect(&hub, &KandaoPanoramaHub::demandChanged, &ctx, [&](bool d) { changes.append(d); });
    CHECK(!hub.demanded());
    hub.addDemand();
    hub.addDemand();
    CHECK(hub.demanded());
    CHECK(changes.isEmpty()); // queued, not inside the caller (an OBS callback)
    QCoreApplication::processEvents();
    CHECK(changes == QVector<bool>{true});
    hub.removeDemand();
    QCoreApplication::processEvents();
    CHECK(hub.demanded());
    CHECK(changes.size() == 1);
    hub.removeDemand();
    hub.removeDemand(); // extra: no underflow, no signal
    QCoreApplication::processEvents();
    CHECK(!hub.demanded());
    CHECK((changes == QVector<bool>{true, false}));
}

void testMdnsAndKandaoDiscovery()
{
    QByteArray p;
    const auto u16 = [&p](int v) {
        p.append(static_cast<char>((v >> 8) & 0xff));
        p.append(static_cast<char>(v & 0xff));
    };
    const auto u32 = [&](quint32 v) {
        u16(static_cast<int>(v >> 16));
        u16(static_cast<int>(v & 0xffff));
    };
    const auto label = [&p](const char *l) {
        p.append(static_cast<char>(std::strlen(l)));
        p.append(l);
    };
    const auto ptr = [&p](int off) {
        p.append(static_cast<char>(0xC0 | (off >> 8)));
        p.append(static_cast<char>(off & 0xff));
    };
    // Answer as NsdManager sends it: PTR + SRV/TXT/A in the additional section, compressed.
    u16(0); u16(0x8400); u16(0); u16(1); u16(0); u16(3);
    const int typeOff = static_cast<int>(p.size());
    label("_http"); label("_tcp");
    const int localOff = static_cast<int>(p.size());
    label("local"); p.append('\0');
    u16(12); u16(1); u32(4500);
    const int rdlenAt = static_cast<int>(p.size());
    u16(0);
    const int instOff = static_cast<int>(p.size());
    label("Kandao-MultiStreamer"); ptr(typeOff);
    p[rdlenAt + 1] = static_cast<char>(p.size() - instOff);
    // SRV
    ptr(instOff); u16(33); u16(0x8001); u32(120);
    const int srvLen = static_cast<int>(p.size()); u16(0);
    const int srvStart = static_cast<int>(p.size());
    u16(0); u16(0); u16(8088);
    const int hostOff = static_cast<int>(p.size());
    label("android-1234"); ptr(localOff);
    p[srvLen + 1] = static_cast<char>(p.size() - srvStart);
    // TXT
    ptr(instOff); u16(16); u16(0x8001); u32(4500);
    const int txtLen = static_cast<int>(p.size()); u16(0);
    const int txtStart = static_cast<int>(p.size());
    label("cameras=0,2,3"); label("basePort=9000"); label("res=1280x720"); label("flag");
    p[txtLen + 1] = static_cast<char>(p.size() - txtStart);
    // A
    ptr(hostOff); u16(1); u16(0x8001); u32(120); u16(4);
    p.append(static_cast<char>(192)); p.append(static_cast<char>(168)); p.append(static_cast<char>(1)); p.append(static_cast<char>(50));

    QVector<MdnsRecord> recs;
    CHECK(MdnsBrowser::parsePacket(p, recs));
    CHECK(recs.size() == 4);
    if (recs.size() == 4) {
        CHECK(recs[0].type == MdnsRecord::PTR);
        CHECK(recs[0].name.join('.') == QStringLiteral("_http._tcp.local"));
        CHECK(recs[0].target.join('.') == QStringLiteral("Kandao-MultiStreamer._http._tcp.local"));
        CHECK(recs[1].type == MdnsRecord::SRV && recs[1].port == 8088);
        CHECK(recs[1].name.value(0) == QStringLiteral("Kandao-MultiStreamer"));
        CHECK(recs[1].target.join('.') == QStringLiteral("android-1234.local"));
        CHECK(recs[2].txt.value(QStringLiteral("cameras")) == QStringLiteral("0,2,3"));
        CHECK(recs[2].txt.value(QStringLiteral("baseport")) == QStringLiteral("9000"));
        CHECK(recs[2].txt.contains(QStringLiteral("flag")));
        CHECK(recs[3].type == MdnsRecord::A && recs[3].address == QHostAddress(QStringLiteral("192.168.1.50")));
    }
    // Truncated or looping packets are rejected, a query is not an answer.
    CHECK(!MdnsBrowser::parsePacket(p.left(40), recs));
    QByteArray loop = p.left(12);
    loop[7] = 1; // one answer whose name points to itself
    loop.append(static_cast<char>(0xC0)); loop.append(static_cast<char>(12));
    CHECK(!MdnsBrowser::parsePacket(loop, recs));
    const QByteArray q = MdnsBrowser::buildQuery({{MdnsBrowser::splitName(QStringLiteral("_hdx._tcp")), MdnsRecord::PTR}});
    CHECK(q.size() == 12 + 17 + 4); // 4_hdx 4_tcp 5local 0, type, class
    CHECK(!MdnsBrowser::parsePacket(q, recs));
    CHECK(MdnsBrowser::splitName(QStringLiteral("_hdx._tcp.local")).size() == 3);

    // Kandao: the TXT pre-filter and the /api/status confirmation.
    MdnsService svc;
    svc.txt.insert(QStringLiteral("cameras"), QStringLiteral("0,2,3"));
    svc.txt.insert(QStringLiteral("baseport"), QStringLiteral("9000"));
    CHECK(KandaoDiscovery::looksLikeMultiStreamer(svc));
    MdnsService ownType;
    ownType.serviceType = QStringLiteral("_kandao._tcp");
    CHECK(KandaoDiscovery::looksLikeMultiStreamer(ownType));
    MdnsService printer;
    printer.txt.insert(QStringLiteral("path"), QStringLiteral("/"));
    CHECK(!KandaoDiscovery::looksLikeMultiStreamer(printer));
    const QByteArray statusJson = R"({"running":true,"ip":"192.168.1.50","webPort":8088,"rtspPort":8554,
        "onvifEnabled":true,"onvifUrl":"http://192.168.1.50:8088/onvif/device_service","mdnsRegistered":true,
        "mdnsName":"Kandao Sala 2","availableCameras":[],"config":{"cameras":"0,2,3"},
        "channels":[{"cameraId":"2","port":9002},{"cameraId":"3","port":9003}]})";
    KandaoDevice dev;
    CHECK(KandaoDiscovery::parseStatus(QJsonDocument::fromJson(statusJson).object(), dev));
    CHECK(dev.name == QStringLiteral("Kandao Sala 2"));
    CHECK((dev.cameras == QStringList{QStringLiteral("2"), QStringLiteral("3")}));
    CHECK(dev.onvifUrl.endsWith(QStringLiteral("/onvif/device_service")));
    CHECK(!KandaoDiscovery::parseStatus(QJsonDocument::fromJson(R"({"status":"ok","webPort":80})").object(), dev));
}

class FakeTools : public McpToolProvider {
public:
    QString serverVersion() const override { return QStringLiteral("9.9.9"); }
    QString instructions() const override { return QStringLiteral("Use the cameras."); }
    QJsonArray tools() const override
    {
        QJsonObject t;
        t.insert(QStringLiteral("name"), QStringLiteral("capture_snapshot"));
        t.insert(QStringLiteral("description"), QStringLiteral("snap"));
        t.insert(QStringLiteral("inputSchema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}});
        return QJsonArray{t};
    }
    QJsonObject callTool(const QString &name, const QJsonObject &args, bool &known) override
    {
        known = name == QLatin1String("capture_snapshot") || name == QLatin1String("fail");
        lastArgs = args;
        if (name == QLatin1String("fail")) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("no camera")}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("width"), 4},
                           {QStringLiteral("mimeType"), QStringLiteral("image/jpeg")},
                           {QStringLiteral("imageBase64"), QStringLiteral("QUJD")},
                           {QStringLiteral("dataUri"), QStringLiteral("data:image/jpeg;base64,QUJD")}};
    }
    QJsonObject lastArgs;
};

QJsonObject rpc(int id, const char *method, const QJsonObject &params = QJsonObject())
{
    return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("method"), QString::fromLatin1(method)},
                       {QStringLiteral("params"), params}};
}

// Sends one raw HTTP request and returns the whole response (the server answers on the
// same thread, so the event loop is pumped here).
QByteArray httpExchange(quint16 port, const QByteArray &request)
{
    QTcpSocket sock;
    sock.connectToHost(QHostAddress::LocalHost, port);
    QElapsedTimer t;
    t.start();
    while (sock.state() != QAbstractSocket::ConnectedState && t.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    sock.write(request);
    QByteArray out;
    while (t.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        out += sock.readAll();
        const qsizetype he = out.indexOf("\r\n\r\n");
        if (he >= 0) {
            const qsizetype cl = out.indexOf("Content-Length: ");
            const int len = cl >= 0 ? out.mid(cl + 16, out.indexOf("\r\n", cl) - cl - 16).toInt() : 0;
            if (out.size() >= he + 4 + len) {
                break;
            }
        }
    }
    return out;
}

void testMcpServer()
{
    FakeTools tools;
    McpServer server(&tools);

    // JSON-RPC
    QJsonObject init = server.handleMessage(rpc(1, "initialize", {{QStringLiteral("protocolVersion"), QStringLiteral("2025-03-26")}}));
    QJsonObject r = init.value(QStringLiteral("result")).toObject();
    CHECK(r.value(QStringLiteral("protocolVersion")).toString() == QStringLiteral("2025-03-26"));
    CHECK(r.value(QStringLiteral("capabilities")).toObject().contains(QStringLiteral("tools")));
    CHECK(r.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("version")).toString() == QStringLiteral("9.9.9"));
    CHECK(r.value(QStringLiteral("instructions")).toString() == QStringLiteral("Use the cameras."));
    CHECK(McpServer::negotiateProtocol(QStringLiteral("1999-01-01")) == QStringLiteral("2025-06-18"));
    CHECK(server.handleMessage(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                           {QStringLiteral("method"), QStringLiteral("notifications/initialized")}})
              .isEmpty());
    CHECK(server.handleMessage(rpc(2, "ping")).contains(QStringLiteral("result")));
    const QJsonArray list =
        server.handleMessage(rpc(3, "tools/list")).value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
    CHECK(list.size() == 1 && list[0].toObject().value(QStringLiteral("name")).toString() == QStringLiteral("capture_snapshot"));

    // tools/call: the JPEG comes out as an image item, not in the text
    r = server.handleMessage(rpc(4, "tools/call", {{QStringLiteral("name"), QStringLiteral("capture_snapshot")},
                                                    {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("maxWidth"), 640}}}}))
            .value(QStringLiteral("result")).toObject();
    CHECK(tools.lastArgs.value(QStringLiteral("maxWidth")).toInt() == 640);
    const QJsonArray content = r.value(QStringLiteral("content")).toArray();
    CHECK(content.size() == 2);
    CHECK(content[0].toObject().value(QStringLiteral("type")).toString() == QStringLiteral("text"));
    CHECK(!content[0].toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("QUJD")));
    CHECK(content[1].toObject().value(QStringLiteral("type")).toString() == QStringLiteral("image"));
    CHECK(content[1].toObject().value(QStringLiteral("data")).toString() == QStringLiteral("QUJD"));
    CHECK(content[1].toObject().value(QStringLiteral("mimeType")).toString() == QStringLiteral("image/jpeg"));
    CHECK(!r.value(QStringLiteral("isError")).toBool());
    CHECK(r.value(QStringLiteral("structuredContent")).toObject().value(QStringLiteral("width")).toInt() == 4);

    r = server.handleMessage(rpc(5, "tools/call", {{QStringLiteral("name"), QStringLiteral("fail")}})).value(QStringLiteral("result")).toObject();
    CHECK(r.value(QStringLiteral("isError")).toBool());
    CHECK(server.handleMessage(rpc(6, "tools/call", {{QStringLiteral("name"), QStringLiteral("nope")}}))
              .value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32602);
    CHECK(server.handleMessage(rpc(7, "resources/list")).value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32601);

    // Nested images (a list of captures) are all extracted.
    const QJsonObject nested{{QStringLiteral("ok"), true},
                             {QStringLiteral("shots"), QJsonArray{QJsonObject{{QStringLiteral("imageBase64"), QStringLiteral("AA==")}},
                                                                  QJsonObject{{QStringLiteral("imageBase64"), QStringLiteral("BB==")},
                                                                              {QStringLiteral("mimeType"), QStringLiteral("image/png")}}}}};
    const QJsonArray nc = mcpToolResultFromJson(nested).value(QStringLiteral("content")).toArray();
    CHECK(nc.size() == 3 && nc[2].toObject().value(QStringLiteral("mimeType")).toString() == QStringLiteral("image/png"));

    // Origin: CLI clients send none; only local pages may call.
    CHECK(McpServer::originAllowed(QByteArray()));
    CHECK(McpServer::originAllowed("http://localhost:3000"));
    CHECK(McpServer::originAllowed("http://127.0.0.1"));
    CHECK(!McpServer::originAllowed("https://evil.example"));
    CHECK(!McpServer::originAllowed("http://localhost.evil.example"));

    // Over HTTP on a real local port
    QString err;
    CHECK(server.listen(0, &err));
    const quint16 port = server.port();
    CHECK(port != 0 && server.isListening());
    const QByteArray body = QJsonDocument(rpc(10, "initialize")).toJson(QJsonDocument::Compact);
    QByteArray resp = httpExchange(port, "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                                         "Accept: application/json, text/event-stream\r\nContent-Length: " +
                                             QByteArray::number(body.size()) + "\r\n\r\n" + body);
    CHECK(resp.startsWith("HTTP/1.1 200"));
    CHECK(resp.contains("Mcp-Session-Id: "));
    CHECK(resp.contains("\"protocolVersion\":\"2025-06-18\""));

    const QByteArray note = R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
    resp = httpExchange(port, "POST /mcp HTTP/1.1\r\nContent-Length: " + QByteArray::number(note.size()) + "\r\n\r\n" + note);
    CHECK(resp.startsWith("HTTP/1.1 202"));
    resp = httpExchange(port, "POST /mcp HTTP/1.1\r\nOrigin: https://evil.example\r\nContent-Length: " +
                                  QByteArray::number(note.size()) + "\r\n\r\n" + note);
    CHECK(resp.startsWith("HTTP/1.1 403"));
    resp = httpExchange(port, "GET /mcp HTTP/1.1\r\n\r\n");
    CHECK(resp.startsWith("HTTP/1.1 405"));
    resp = httpExchange(port, "POST /mcp HTTP/1.1\r\nContent-Length: 3\r\n\r\n{x}");
    CHECK(resp.startsWith("HTTP/1.1 400") && resp.contains("-32700"));
    server.close();
    CHECK(!server.isListening());
}

} // namespace

// A tiny stand-in for the app's WebServer: answers per path, records the POST bodies.
class FakeKandaoApp : public QObject {
public:
    QTcpServer server{this}; // a child, so it moves to the app thread too
    QByteArray lastPost;
    QString lastPath;
    void begin()
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this]() {
            QTcpSocket *s = server.nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, s, [this, s]() {
                static QByteArray buf;
                buf += s->readAll();
                const qsizetype he = buf.indexOf("\r\n\r\n");
                if (he < 0) return;
                const qsizetype cl = buf.toLower().indexOf("content-length: ");
                const int len = cl >= 0 ? buf.mid(cl + 16, buf.indexOf("\r\n", cl) - cl - 16).toInt() : 0;
                if (buf.size() < he + 4 + len) return;
                const QList<QByteArray> rl = buf.left(buf.indexOf("\r\n")).split(' ');
                lastPath = QString::fromLatin1(rl.value(1));
                lastPost = buf.mid(he + 4, len);
                buf.clear();
                QByteArray body = R"({"error":"Not found"})";
                QByteArray status = "404 Not Found";
                QByteArray type = "application/json";
                QByteArray extra;
                if (lastPath == QLatin1String("/api/kandao/param")) {
                    status = "200 OK";
                    body = R"({"ok":true,"applied":{"evValue":"ok","fovLock":"hidl_err:x"}})";
                } else if (lastPath.startsWith(QLatin1String("/api/status"))) {
                    status = "200 OK";
                    body = R"({"status":"ok","channels":[{"cameraId":"0","port":9000}],"mdnsName":"Sala"})";
                } else if (lastPath == QLatin1String("/snapshot/2.jpg")) {
                    status = "200 OK";
                    type = "image/jpeg";
                    body = "JPEGDATA";
                    extra = "X-Capture-NTP-Ms: 1234\r\n";
                }
                s->write("HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\n" + extra +
                         "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
            });
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        });
    }
};

void testKandaoAppApi()
{
    CHECK(KandaoAppApi::normalizeBaseUrl(QStringLiteral("192.168.1.50")) == QStringLiteral("http://192.168.1.50:8088"));
    CHECK(KandaoAppApi::normalizeBaseUrl(QStringLiteral("10.0.0.2:9000")) == QStringLiteral("http://10.0.0.2:9000"));
    CHECK(KandaoAppApi::normalizeBaseUrl(QStringLiteral("http://kandao.local:8088/api/")) == QStringLiteral("http://kandao.local:8088"));
    CHECK(KandaoAppApi::normalizeBaseUrl(QStringLiteral("  ")).isEmpty());

    const QJsonObject args{{QStringLiteral("device"), QStringLiteral("x")},
                           {QStringLiteral("evValue"), 2},
                           {QStringLiteral("cameras"), QStringLiteral("0,2")},
                           {QStringLiteral("bogus"), 1}};
    CHECK(KandaoAppApi::pick(args, KandaoAppApi::controlKeys()) == QJsonObject({{QStringLiteral("evValue"), 2}}));
    CHECK(KandaoAppApi::pick(args, KandaoAppApi::configKeys()) == QJsonObject({{QStringLiteral("cameras"), QStringLiteral("0,2")}}));

    KandaoDirectory &dir = KandaoDirectory::instance();
    dir.clear();
    QString err;
    CHECK(dir.resolve(QString(), QString(), &err).isEmpty() && !err.isEmpty());
    CHECK(dir.resolve(QString(), QStringLiteral("10.0.0.9"), &err) == QStringLiteral("http://10.0.0.9:8088"));
    KandaoDevice a;
    a.name = QStringLiteral("Sala 1");
    a.baseUrl = QStringLiteral("http://10.0.0.1:8088");
    KandaoDevice b;
    b.name = QStringLiteral("Sala 2");
    b.baseUrl = QStringLiteral("10.0.0.2");
    dir.remember(a);
    dir.remember(b);
    dir.remember(a); // no duplicate
    CHECK(dir.devices().size() == 2);
    CHECK(dir.resolve(QStringLiteral("sala 2"), QString()) == QStringLiteral("http://10.0.0.2:8088"));
    CHECK(dir.resolve(QString(), QString(), &err).isEmpty()); // two known, none named
    CHECK(dir.resolve(QStringLiteral("Sala 9"), QString(), &err).isEmpty() && err.contains(QStringLiteral("Sala 9")));
    dir.clear();

    // Over HTTP, the app on another thread (the request blocks this one).
    QThread appThread;
    FakeKandaoApp app;
    app.moveToThread(&appThread);
    appThread.start();
    QMetaObject::invokeMethod(&app, [&app]() { app.begin(); }, Qt::BlockingQueuedConnection);
    const QString base = QStringLiteral("127.0.0.1:%1").arg(app.server.serverPort());

    KandaoHttpResult r = KandaoAppApi::post(base, QStringLiteral("/api/kandao/param"), QJsonObject{{QStringLiteral("evValue"), 2}});
    CHECK(r.ok && r.status == 200);
    CHECK(QJsonDocument::fromJson(app.lastPost).object().value(QStringLiteral("evValue")).toInt() == 2);
    CHECK(r.json.value(QStringLiteral("applied")).toObject().value(QStringLiteral("fovLock")).toString().startsWith(QStringLiteral("hidl_err")));

    r = KandaoAppApi::get(base, QStringLiteral("/api/status"));
    CHECK(r.ok && r.json.value(QStringLiteral("mdnsName")).toString() == QStringLiteral("Sala"));

    r = KandaoAppApi::get(base, QStringLiteral("/snapshot/2.jpg"));
    CHECK(r.ok && r.body == "JPEGDATA" && r.headers.value("x-capture-ntp-ms") == "1234");

    r = KandaoAppApi::get(base, QStringLiteral("/api/nope"));
    CHECK(!r.ok && r.status == 404 && r.error == QStringLiteral("Not found"));

    r = KandaoAppApi::get(QStringLiteral("127.0.0.1:1"), QStringLiteral("/api/status"), 1000);
    CHECK(!r.ok && r.status == 0 && !r.error.isEmpty());

    appThread.quit();
    appThread.wait();
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    Q_UNUSED(app);

    testAuth();
    testWsDiscoveryParser();
    testSystemDateAndTimeParser();
    testDeviceInfoServicesCapabilities();
    testProfilesUrisPresetsAndFaults();
    testPtzStatusLimitsAndKeys();
    testPanoramaBuilderMapperAndStore();
    testStreamOptionsAndProfilesSerialization();
    testPanoramaAreaZoomMapping();
    testFisheyeStitcherAndKandaoClient();
    testKandaoPanoramaHub();
    testMdnsAndKandaoDiscovery();
    testMcpServer();
    testKandaoAppApi();

    if (g_failures > 0) {
        std::fprintf(stderr, "%d test check(s) FAILED.\n", g_failures);
        return EXIT_FAILURE;
    }

    std::printf("All ONVIF core unit tests passed.\n");
    return EXIT_SUCCESS;
}
