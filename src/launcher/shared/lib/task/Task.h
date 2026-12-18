#pragma once
#include <functional>

namespace coop::launcher::task {

// Work off the window's thread (downloads, the release list, copying files); its result comes back with Post.
void Async(std::function<void()> work);
// Runs fn on the window's thread soon: the window drains the queue and draws a new frame.
void Post(std::function<void()> fn);

// the window's side
void SetWake(void (*wake)());
void RunPosted();

}  // namespace coop::launcher::task
