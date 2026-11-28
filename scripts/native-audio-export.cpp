// 使用 CDKit 的音库解析器和原生解码模块导出内嵌 PCM；无需修改 CDKit。
// Export embedded PCM with CDKit's bank parser and native decoder without modifying CDKit.
#include "cdf/audio_bank.h"
#include "cdf/file_io.h"
#include "audio_decode.h"
#include <fstream>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 3) return 2;
        const auto bank = cdf::bnk::parse(cdf::read_file(argv[1]));
        const auto hierarchy = cdf::bnk::read_hirc(bank);
        const std::filesystem::path output(argv[2]);
        std::filesystem::create_directories(output);
        for (const auto& object : hierarchy.items) {
            if (!object.parsed()) throw std::runtime_error("Unparsed bank object");
            std::cout << cdf::audio::describe_object(object, {}) << '\n';
        }
        for (const auto id : cdf::bnk::media_ids(bank)) {
            const auto mediaBytes = cdf::bnk::media(bank, id);
            const auto decoded = media::decode_game_audio(*mediaBytes, std::to_string(id) + ".wem");
            if (!decoded.error.empty()) throw std::runtime_error(decoded.error);
            const auto wav = cdf::wem::write_wav(decoded.pcm);
            const auto path = output / (std::to_string(id) + ".wav");
            cdf::write_file_atomic(path, wav);
            std::cout << "PCM " << id << ' ' << decoded.pcm.rate << ' ' << decoded.pcm.channels
                << ' ' << decoded.pcm.frames() << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
