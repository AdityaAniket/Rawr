#pragma once
#include <rawr/raw_gpu_pipeline/FrameParameters.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>
namespace rawr::raw_gpu_pipeline {
// Rexolution: refines a finished Rexture merge on a finer grid (by default all of it, 12.5 -> 24 MP) against all raw frames of the burst
// (merge_rexture/shaders/rx_superres.comp has the model). It needs every frame again after the merge, with the flow and
// robustness the merge found for it: recordKeep stores those while the merge runs.
//
//   prepare -> recordKeep (each frame, reference included) -> [GPU done] solveFrames -> recordStep 0 .. steps() - 1
//
// The steps are pieces of one computation, short enough for a live preview to run in between. The caller submits and
// waits; nothing here touches a queue. The output lives until releaseOutput().
class RextureSuperRes final {
   public:
    // Larger frames are left alone: the lens does not feed a finer grid there, and the memory would not fit.
    static constexpr std::uint64_t kMaxPixels = 16'000'000;
    static constexpr bool supports(std::uint32_t width, std::uint32_t height) noexcept {
        return width >= 512u && height >= 512u && (width & 1u) == 0u && (height & 1u) == 0u &&
               std::uint64_t(width) * height <= kMaxPixels;
    }
    // The part of the frame to refine, in raw pixels (even position and size), and output pixels per raw pixel along a side.
    // A sample of the sensor is taken as at most 3 x 3 output pixels, so the scale ends at 2.
    static constexpr double kDefaultScale = 18.0 / 13.0, kMaxScale = 2.0;
    struct Grid {
        std::uint32_t x = 0, y = 0, width = 0, height = 0;
        double scale = kDefaultScale;
        [[nodiscard]] VkExtent2D extent() const noexcept {
            const auto side = [this](std::uint32_t n) { return std::uint32_t(double(n) * scale + 1e-6) / 2u * 2u; };
            return {side(width), side(height)};
        }
        [[nodiscard]] bool fits(std::uint32_t frameWidth, std::uint32_t frameHeight) const noexcept {
            return ((x | y | width | height) & 1u) == 0u && width >= 256u && height >= 256u && x <= frameWidth && y <= frameHeight &&
                   width <= frameWidth - x && height <= frameHeight - y && scale >= 1.0 && scale <= kMaxScale;
        }
    };
    static Grid wholeFrame(std::uint32_t width, std::uint32_t height) noexcept { return {0u, 0u, width, height, kDefaultScale}; }
    // For a digital zoom: the middle 1/zoom of the frame at the scale that gives about targetPixels. Past kMaxScale the output
    // is smaller than that; the rest is left to an ordinary enlargement.
    static Grid zoomed(std::uint32_t width, std::uint32_t height, double zoom, std::uint64_t targetPixels) noexcept {
        Grid g;
        zoom = std::max(zoom, 1.0);
        g.width = std::uint32_t(width / zoom + 1e-6) / 2u * 2u;
        g.height = std::uint32_t(height / zoom + 1e-6) / 2u * 2u;
        g.x = (width - g.width) / 4u * 2u;
        g.y = (height - g.height) / 4u * 2u;
        const double pixels = std::max(double(g.width) * g.height, 1.0);
        g.scale = std::clamp(std::sqrt(double(targetPixels) / pixels), 1.0, kMaxScale);
        return g;
    }
    // Upper estimate of the GPU memory of one run, output included; the raw frames are the caller's.
    static std::uint64_t estimateBytes(std::uint32_t width, std::uint32_t height, std::uint32_t frames, const Grid& grid) noexcept;

    RextureSuperRes() = default;
    ~RextureSuperRes() { reset(); }
    RextureSuperRes(const RextureSuperRes&) = delete;
    RextureSuperRes& operator=(const RextureSuperRes&) = delete;

    // Pipelines are kept between runs. Slow the first time; may run on a worker before prepare().
    void createPipelines(VkDevice device);
    // Buffers and images for a burst of `frames`. Throws when the memory is not there. flowWidth x flowHeight: the grid of
    // the merge's finest flow.
    void prepare(VkPhysicalDevice physical, VkDevice device, std::uint32_t width, std::uint32_t height, const Grid& grid, std::uint32_t frames,
                 std::uint32_t flowWidth, std::uint32_t flowHeight);
    // Stores what the merge found for a frame. The reference has neither flow nor trust (null).
    void recordKeep(VkCommandBuffer cmd, std::uint32_t frame, VkImageView raw, VkImageView flow, VkImageView trust);

    struct Input {
        VkImageView merged = VK_NULL_HANDLE;    // RGBA16F, camera colours, 1 = white
        VkImageView detail = VK_NULL_HANDLE;    // RG16F: what Rexturation added to it (null: nothing)
        std::vector<VkImageView> raw;           // R16_UINT
        std::vector<RawNormalization> levels;
        std::uint32_t reference = 0;
        std::array<float, 3> whiteBalance{{1.0f, 1.0f, 1.0f}};
        float noiseAlpha = 0.0f, noiseBeta = 0.0f;
        std::vector<std::uint32_t> defects;     // hot pixels (y * width + x): not used in any frame
        std::uint32_t cfa = 0;                  // 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    };
    // CPU part, once every recordKeep has finished on the GPU: the frames' brightness against the reference, the way back
    // of their flows, and the list of steps.
    void solveFrames(const Input& input);
    [[nodiscard]] std::uint32_t steps() const noexcept { return std::uint32_t(steps_.size()); }
    void recordStep(VkCommandBuffer cmd, std::uint32_t step);

    [[nodiscard]] VkImage outputImage() const noexcept { return output_.image; }
    [[nodiscard]] VkImageView outputView() const noexcept { return output_.view; }
    [[nodiscard]] VkExtent2D outputSize() const noexcept { return grid_.extent(); }
    void releaseWorkspace() noexcept;   // everything but pipelines and output; the GPU must be done
    void releaseOutput() noexcept;
    void reset() noexcept;

   private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* mapped = nullptr;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;   // null: in workMemory_
        VkImageView view = VK_NULL_HANDLE;
    };
    struct Push;
    enum Stage : std::uint32_t;
    static constexpr std::uint32_t kStages = 19;
    static constexpr std::uint32_t kCollected = 2;   // groups of four frames one collecting pass takes (4: slower on Adreno)
    // Work images are needed from one phase of a strip to another; those that never meet share memory.
    enum Phase : int { Enlarge, Collect, Smooth, Prepare, Iterate, Finish };
    struct Work {
        Image* image;
        std::uint32_t width, height;
        VkFormat format;
        int from, to;
        VkDeviceSize bytes, offset;
    };
    using Commands = std::vector<std::function<void(VkCommandBuffer)>>;

    Buffer makeBuffer(VkDeviceSize bytes, bool device) const;
    Image makeImage(std::uint32_t width, std::uint32_t height, VkFormat format, VkImageUsageFlags usage, std::uint32_t layers) const;
    std::uint32_t memoryType(std::uint32_t bits, VkMemoryPropertyFlags flags) const;
    void destroy(Buffer& b) const noexcept;
    void destroy(Image& i) const noexcept;
    void makeWorkImages();
    void beginPhase(VkCommandBuffer cmd, int phase) const;
    void dispatch(VkCommandBuffer cmd, Stage stage, VkDescriptorSet set, const Push& push, std::uint32_t width,
                  std::uint32_t height, bool wait = true) const;
    struct Sampled { std::uint32_t binding; VkImageView view; VkSampler sampler; std::uint32_t element = 0; };
    struct Stored { std::uint32_t binding, element; VkImageView view; };
    VkDescriptorSet makeSet(const std::vector<Sampled>& sampled, const std::vector<Stored>& stored);
    std::size_t maskOffset() const noexcept;   // of the defect mask, in words of kept_
    void planSteps(const Input& input);

    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipelines_[kStages]{};
    VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE, border_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    Grid grid_{};
    std::uint32_t width_ = 0, height_ = 0, frames_ = 0, batches_ = 0, flowWidth_ = 0, flowHeight_ = 0;
    std::uint32_t trustWidth_ = 0, trustHeight_ = 0, blocksX_ = 0, blocksY_ = 0;
    std::uint32_t windowWidth_ = 0, windowHeight_ = 0, outWidth_ = 0, outHeight_ = 0;   // one strip with its margins
    Buffer frameTable_{}, parts_{}, scalars_{}, kept_{}, upload_{};
    Image flow_{}, inverse_{}, trust_{}, output_{};
    std::vector<Image> weights_;   // per batch
    Image rows_{}, z_{}, cover_{}, data_{}, residual4_[kCollected]{}, model_[kCollected]{}, energy_[2]{}, noise_[2]{}, smooth_{}, diagonal_{}, pull_{},
        residual_{}, direction_{}, solved_{}, applied_{};
    std::vector<Work> work_;
    VkDeviceMemory workMemory_ = VK_NULL_HANDLE;
    std::vector<Commands> steps_;
};
}  // namespace rawr::raw_gpu_pipeline
