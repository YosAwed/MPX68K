import Foundation
import XCTest

// The ephemeral session never contacts the distribution server.
private class StubDownload: URLProtocol {
    var count: Int { 1 << 20 }
    var headers: [String: String] { [:] }

    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                       httpVersion: nil, headerFields: headers)!
        client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
        client?.urlProtocol(self, didLoad: Data(count: count))
        client?.urlProtocolDidFinishLoading(self)
    }

    override func stopLoading() {}
}

private final class OversizeBody: StubDownload {
    override var count: Int { (1 << 20) + 1 }
}

private final class OversizeHeader: StubDownload {
    override var count: Int { 0 }
    override var headers: [String: String] { ["Content-Length": "1048577"] }
}

final class DownloadTests: XCTestCase {
    func testResponseLimits() async throws {
        for stub in [StubDownload.self, OversizeBody.self, OversizeHeader.self] {
            let config = URLSessionConfiguration.ephemeral
            config.protocolClasses = [stub]
            let session = URLSession(configuration: config)
            defer { session.invalidateAndCancel() }
            do {
                _ = try await SharpIPLROMDownload.download(session: session)
                XCTFail("Synthetic response must not install a ROM")
            } catch SharpIPLROMDownload.Failure.missingROM {
                // Exactly 1 MiB should reach the parser.
                XCTAssertTrue(stub == StubDownload.self)
            } catch SharpIPLROMDownload.Failure.tooLarge {
                XCTAssertTrue(stub != StubDownload.self)
            }
        }
    }
}
