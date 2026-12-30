fn main(){ let p=std::env::args().nth(1).unwrap(); for e in rf_archive::list(std::path::Path::new(&p)).unwrap(){println!("{} {}",e.path,e.size);} }
